#include "core/crypto_identity.h"
#include "core/intercom_core.h"
#include "core/lan_beacon.h"
#include "core/message_service.h"
#include "core/panel_leds.h"
#include "platform/win32_hal.h"

#include <shellapi.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Native Windows 11 Intercom GUI ("Virtueel Kastje" — Zero-DLL Standalone)
 *
 * - 'UHUR' v2 Zero-Magic Encryption + 100% Off-Grid Multi-NIC LAN Discovery.
 * - Zero global variables: WinAppRuntime_Owned* bound to HWND GWLP_USERDATA.
 * - Zero C heap allocations: static config tables + stack-bounded buffers.
 * - Starts immediately with ZERO config (defaults to kring="thuis", port=4711),
 *   or reads optional uhura.txt next to uhura.exe.
 * ========================================================================= */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
  #define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002U
#endif

enum {
    WIN_UI_WIDTH      = 470,
    WIN_UI_HEIGHT     = 690,  /* + messages block (fase 1b) */
    WIN_MSG_ROWS      = 4U,   /* Newest messages shown in the window */
    WIN_TRAY_ID       = 1U,
    WIN_TOAST_W       = 360,
    WIN_TOAST_H       = 92,
    WIN_TOAST_MARGIN  = 12,
    WM_UHURA_TRAY     = WM_APP + 1,
    WIN_TIMER_ID      = 1U,
    WIN_TIMER_MS      = 20U, /* Fallback during Win32 title-bar drag modal loop */
    WIN_POLL_TIMER_MS = 4U,  /* High-resolution waitable timer wakeup */
    WIN_FRAME_STEP_US = (uint64_t)UHURA_FRAME_DURATION_MS * 1000ULL,
    MAX_CONFIG_ITEMS  = 16U,
    KRING_STR_MAX     = 48U,
    SERVER_SPEC_MAX   = 128U
};

typedef enum {
    HELD_BTN_NONE = 0,
    HELD_BTN_NORMAL_PTT,
    HELD_BTN_CARE_PTT
} HeldTalkButton;

typedef struct {
    char          local_name[UHURA_STATION_NAME_MAX];
    char          bind_ip[UHURA_WIN_IP_STR_MAX];
    char          keyfile_path[MAX_PATH];
    char          kringen[UHURA_MAX_KRINGEN][KRING_STR_MAX];
    uint8_t       kring_count;
    char          servers[UHURA_SB_MAX_SERVERS][SERVER_SPEC_MAX];
    uint8_t       server_count;
    UdpPort       bind_port;
    VolumePercent initial_volume;
    ChimeMode     chime_mode;
    WinAudioMode  audio_mode;
    NodeId        allow_listen_nodes[MAX_CONFIG_ITEMS];
    size_t        allow_listen_node_count;
} StartupConfig;

typedef struct {
    IntercomCore_Owned      core;
    WinUdpTransport_Owned   udp;
    WinLanDiscovery_Owned   discovery;
    SwitchboardClient_Owned sb_client;
    KringKeyring_Owned      keyring;
    WinAudioHal_Owned       audio;
    HWND                  hwnd;
    HANDLE                tick_timer_event;
    WSAEVENT              net_rx_event;
    HFONT                 font_title;
    HFONT                 font_body;
    HFONT                 font_bold;
    HFONT                 font_mono;
    NodeId                local_node_id;
    NodePublicKey         local_pubkey;
    BootSessionSalt       local_boot_salt;
    NodeCodeString        local_node_code;
    char                  local_name[UHURA_STATION_NAME_MAX];
    char                  primary_kring[KRING_STR_MAX];
    UdpPort               bind_port;
    LARGE_INTEGER         qpc_freq;
    uint64_t              next_tick_us;
    MonotonicTimeUs       last_beacon_tx;
    MonotonicTimeUs       copied_feedback_until;
    HeldTalkButton        held_button;
    bool                  space_ptt_held;
    uint32_t              synth_phase_q32;
    uint32_t              synth_ticks;
    uint32_t              ui_refresh_div;
    uint32_t              sb_tick_div;
    /* Messages fase 1b: one VirtualAlloc arena at start (~1.25 MB, never on the
     * stack), freed + zeroed at exit. NULL = messages off, intercom still works. */
    MessageService_Owned *msgs;
    bool                  tray_added;
    DWORD                 tray_last_error;   /* Diagnostics: GetLastError of the last tray call */
    uint32_t              notify_sent;       /* Balloons accepted by Shell_NotifyIconW */
    uint32_t              notify_failed;
    HWND                  toast_hwnd;        /* Own notification window (always works) */
    bool                  toast_is_test;     /* F9: stays until clicked */
    char                  toast_title[96];
} WinAppRuntime_Owned;

static const int16_t WIN_SINE_32[32] = {
       0,   978,  1919,  2786,  3546,  4170,  4634,  4919,
    5016,  4919,  4634,  4170,  3546,  2786,  1919,   978,
       0,  -978, -1919, -2786, -3546, -4170, -4634, -4919,
   -5016, -4919, -4634, -4170, -3546, -2786, -1919,  -978
};

static void copy_str_safe(char *dst, size_t cap, const char *src) {
    assert(dst != NULL);
    assert(cap > 0U);
    memset(dst, 0, cap);
    if (src == NULL) {
        return;
    }
    for (size_t i = 0U; i < (cap - 1U); ++i) {
        if (src[i] == '\0') {
            break;
        }
        dst[i] = src[i];
    }
}

static char *trim_whitespace(char *s) {
    while ((*s != '\0') && isspace((unsigned char)*s)) {
        ++s;
    }
    size_t len = strlen(s);
    while ((len > 0U) && isspace((unsigned char)s[len - 1U])) {
        s[len - 1U] = '\0';
        --len;
    }
    return s;
}

static bool parse_u16_str(const char *s, uint16_t *out_val) {
    if ((s == NULL) || (s[0] == '\0') || (out_val == NULL)) {
        return false;
    }
    char *endp = NULL;
    const unsigned long v = strtoul(s, &endp, 10);
    if ((endp == s) || (*endp != '\0') || (v > 65535UL)) {
        return false;
    }
    *out_val = (uint16_t)v;
    return true;
}

static void add_kring_to_cfg(StartupConfig *cfg, const char *kring_str) {
    assert(cfg != NULL);
    if ((kring_str == NULL) || (kring_str[0] == '\0')) {
        return;
    }
    if (cfg->kring_count < (uint8_t)UHURA_MAX_KRINGEN) {
        copy_str_safe(cfg->kringen[cfg->kring_count], (size_t)KRING_STR_MAX, kring_str);
        cfg->kring_count = (uint8_t)(cfg->kring_count + 1U);
    }
}

/* Parses "uhura1.hexnut.net:4711, uhura2.hexnut.net:4711" into cfg->servers */
static void append_server_specs_to_cfg(StartupConfig *cfg, const char *list_str) {
    assert(cfg != NULL);
    if (list_str == NULL) {
        return;
    }
    const char *p = list_str;
    for (size_t guard = 0U; (guard < 4U) && (*p != '\0'); ++guard) {
        while ((*p != '\0') && (isspace((unsigned char)*p) || (*p == ',') || (*p == ';'))) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *tok = p;
        while ((*p != '\0') && (*p != ',') && (*p != ';')) {
            ++p;
        }
        size_t tlen = (size_t)(p - tok);
        while ((tlen > 0U) && isspace((unsigned char)tok[tlen - 1U])) {
            --tlen;
        }
        if ((tlen > 0U) && (tlen < (size_t)SERVER_SPEC_MAX) &&
            (cfg->server_count < (uint8_t)UHURA_SB_MAX_SERVERS)) {
            memset(cfg->servers[cfg->server_count], 0, (size_t)SERVER_SPEC_MAX);
            memcpy(cfg->servers[cfg->server_count], tok, tlen);
            cfg->server_count = (uint8_t)(cfg->server_count + 1U);
        }
    }
}

static bool is_win_local_nic_ipv4(const WinLanDiscovery_Owned *disc, Ipv4BigEndian ip) {
    if ((disc == NULL) || !disc->is_open || (ip.addr_be == 0U)) {
        return false;
    }
    for (uint8_t i = 0U; i < disc->iface_count; ++i) {
        if (ntohl(disc->ifaces[i].iface_addr.s_addr) == ip.addr_be) {
            return true;
        }
    }
    return false;
}

static SbClientNoncePair win_draw_sb_nonces(void) {
    SbClientNoncePair pair = {0};
    (void)WinCryptoHal_random_nonce24(&pair.card_nonce);
    (void)WinCryptoHal_random_nonce24(&pair.outer_nonce);
    return pair;
}

/* Parses comma/semicolon-separated NodeCodes ("XXXX-XXXX-XXXX-XXXX") */
static void append_allow_listen_codes(StartupConfig *cfg, const char *list_str) {
    assert(cfg != NULL);
    if (list_str == NULL) {
        return;
    }

    const char *p = list_str;
    for (size_t guard = 0U; (guard < (size_t)MAX_CONFIG_ITEMS) && (*p != '\0'); ++guard) {
        while ((*p != '\0') && (isspace((unsigned char)*p) || (*p == ',') || (*p == ';'))) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *tok = p;
        while ((*p != '\0') && (*p != ',') && (*p != ';')) {
            ++p;
        }
        size_t tok_len = (size_t)(p - tok);
        while ((tok_len > 0U) && isspace((unsigned char)tok[tok_len - 1U])) {
            --tok_len;
        }
        if (tok_len == 0U) {
            continue;
        }

        NodeId parsed = {0};
        if (CryptoIdentity_parse_node_code(
                (ByteSlice_Loaned){ .data = (const uint8_t *)tok, .len = tok_len },
                &parsed
            ) == CRYPTO_OK) {
            if (cfg->allow_listen_node_count < (size_t)MAX_CONFIG_ITEMS) {
                cfg->allow_listen_nodes[cfg->allow_listen_node_count] = parsed;
                cfg->allow_listen_node_count += 1U;
            }
        }
    }
}

static MonotonicTimeUs win_monotonic_us(const WinAppRuntime_Owned *app) {
    LARGE_INTEGER counter;
    (void)QueryPerformanceCounter(&counter);
    const uint64_t ticks = (uint64_t)counter.QuadPart;
    const uint64_t freq  = (uint64_t)app->qpc_freq.QuadPart;
    const uint64_t sec   = ticks / freq;
    const uint64_t rem   = ticks % freq;
    return (MonotonicTimeUs){
        .us = (sec * 1000000ULL) + ((rem * 1000000ULL) / freq)
    };
}

static WinLanDiscoveryBeaconParams make_win_beacon_params(const WinAppRuntime_Owned *app) {
    return (WinLanDiscoveryBeaconParams){
        .keyring          = &app->keyring,
        .local_node_id    = app->local_node_id,
        .local_pubkey     = app->local_pubkey,
        .local_boot_salt  = app->local_boot_salt,
        .local_audio_port = app->bind_port,
        .station_name     = app->local_name
    };
}

/* Copies local "XXXX-XXXX-XXXX-XXXX" NodeCode to the Windows Clipboard */
static void copy_node_code_to_clipboard(HWND hwnd, const char *code_str) {
    if ((code_str == NULL) || (OpenClipboard(hwnd) == 0)) {
        return;
    }
    (void)EmptyClipboard();
    const size_t len = strlen(code_str) + 1U;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, len);
    if (hMem != NULL) {
        void *ptr = GlobalLock(hMem);
        if (ptr != NULL) {
            memcpy(ptr, code_str, len);
            (void)GlobalUnlock(hMem);
            (void)SetClipboardData(CF_TEXT, hMem);
        } else {
            (void)GlobalFree(hMem);
        }
    }
    (void)CloseClipboard();
}

/* Loads optional uhura.txt located next to uhura.exe */
static void load_uhura_txt_next_to_exe(StartupConfig *cfg) {
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(NULL, path, (DWORD)sizeof(path));
    if ((n == 0U) || (n >= (DWORD)(sizeof(path) - 16U))) {
        return;
    }

    char *last_sep = strrchr(path, '\\');
    if (last_sep == NULL) {
        last_sep = strrchr(path, '/');
    }
    if (last_sep != NULL) {
        copy_str_safe(last_sep + 1, sizeof(path) - (size_t)(last_sep + 1 - path), "uhura.txt");
    } else {
        copy_str_safe(path, sizeof(path), "uhura.txt");
    }

    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        return;
    }

    char line[256];
    for (size_t guard = 0U; (guard < 256U) && (fgets(line, (int)sizeof(line), fp) != NULL); ++guard) {
        char *trimmed = trim_whitespace(line);
        if ((trimmed[0] == '\0') || (trimmed[0] == '#') || (trimmed[0] == ';')) {
            continue;
        }
        char *eq = strchr(trimmed, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        const char *key = trim_whitespace(trimmed);
        const char *val = trim_whitespace(eq + 1);

        uint16_t tmp_u16 = 0U;
        if (strcmp(key, "name") == 0) {
            copy_str_safe(cfg->local_name, sizeof(cfg->local_name), val);
        } else if (strcmp(key, "kring") == 0) {
            add_kring_to_cfg(cfg, val);
        } else if (strcmp(key, "server") == 0) {
            append_server_specs_to_cfg(cfg, val);
        } else if (strcmp(key, "bind") == 0) {
            copy_str_safe(cfg->bind_ip, sizeof(cfg->bind_ip), val);
        } else if (strcmp(key, "port") == 0) {
            if (parse_u16_str(val, &tmp_u16) && (tmp_u16 > 0U)) {
                cfg->bind_port.port = tmp_u16;
            }
        } else if (strcmp(key, "volume") == 0) {
            if (parse_u16_str(val, &tmp_u16) && (tmp_u16 <= 100U)) {
                cfg->initial_volume.pct = (uint8_t)tmp_u16;
            }
        } else if (strcmp(key, "allow_listen") == 0) {
            append_allow_listen_codes(cfg, val);
        }
    }

    (void)fclose(fp);
}

static void win_drain_tx(WinAppRuntime_Owned *app) {
    const MonotonicTimeUs now = win_monotonic_us(app);

    SbClientTxDatagram_Owned ctrl_tx = {0};
    for (size_t cg = 0U; cg < (size_t)UHURA_SB_CLIENT_OUTBOX_CAP; ++cg) {
        if (SwitchboardClient_pop_ctrl_tx_move(&app->sb_client, &ctrl_tx) != SB_CLI_OK) {
            break;
        }
        (void)WinUdpTransport_send_to_endpoint(
            &app->udp,
            ctrl_tx.destination,
            SbWirePacket_loan(&ctrl_tx.packet)
        );
    }

    TxEnvelope_Owned env = {0};
    for (size_t g = 0U; g < (size_t)UHURA_TX_OUTBOX_CAPACITY; ++g) {
        if (IntercomCore_pop_tx_move(&app->core, &env) != CORE_OK) {
            break;
        }

        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            const StationId slot = { .id = id };
            if (!TargetPeerMask_contains(env.recipients, slot)) {
                continue;
            }

            SbClientRoutedPacket_Owned routed = {0};
            if (SwitchboardClient_route_v2_tx(
                    &app->sb_client,
                    (SbClientRouteTxParams){
                        .recipient_slot = slot,
                        .packet_kind    = env.kind,
                        .v2_datagram    = WireDatagram_loan(&env.datagram),
                        .now            = now
                    },
                    &routed
                ) == SB_CLI_OK) {
                (void)WinUdpTransport_send_to_endpoint(
                    &app->udp,
                    routed.destination,
                    SbWirePacket_loan(&routed.wire_packet)
                );
            } else {
                (void)WinUdpTransport_send_fanout(
                    &app->udp,
                    (WinUdpFanoutParams){
                        .recipients = TargetPeerMask_from_station(slot),
                        .datagram   = WireDatagram_loan(&env.datagram)
                    }
                );
            }
        }
    }
}

static void fill_win_synth_mic(WinAppRuntime_Owned *app, PcmFrame_Owned *out_mic) {
    PcmFrame_init_silence(out_mic);
    app->synth_ticks += 1U;
    const DuplexState st = DuplexGate_state(&app->core.duplex_gate);
    if (st == DUPLEX_STATE_TRANSMITTING) {
        for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
            out_mic->samples[i] = WIN_SINE_32[(app->synth_phase_q32 >> 27U) & 0x1FU];
            app->synth_phase_q32 += 39370534U;
        }
    } else if ((st == DUPLEX_STATE_AUTO_REPLY_TX) &&
               ((app->synth_ticks % (uint32_t)UHURA_FRAMES_PER_SECOND) < 4U)) {
        for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
            out_mic->samples[i] =
                (int16_t)(WIN_SINE_32[(app->synth_phase_q32 >> 27U) & 0x1FU] >> 3);
            app->synth_phase_q32 += 19685267U;
        }
    }
}

/* =========================================================================
 * UI Hit-Box Geometry & Double-Buffered GDI Rendering
 * ========================================================================= */
typedef struct {
    RECT        rect;
    COLORREF    bg;
    COLORREF    border;
    COLORREF    title_fg;
    COLORREF    sub_fg;
    HFONT       title_font;
    HFONT       sub_font;
    const char *title_text;
    const char *sub_text;
} TwoLineBoxParams;

static RECT rect_copy_code_button(void) { return (RECT){ 346, 78, 454, 104 }; }
static RECT rect_talk_button(void)      { return (RECT){ 16, 352, 454, 412 }; }
static RECT rect_care_button(void)      { return (RECT){ 16, 420, 454, 478 }; }
static RECT rect_stop_mic_button(void)  { return (RECT){ 16, 488, 146, 526 }; }
static RECT rect_vol_down_button(void)  { return (RECT){ 156, 488, 234, 526 }; }
static RECT rect_vol_up_button(void)    { return (RECT){ 242, 488, 320, 526 }; }
static RECT rect_all_call_button(void)  { return (RECT){ 330, 488, 454, 526 }; }

static RECT rect_peer_row(size_t row_idx) {
    const int top = 132 + ((int)row_idx * 35);
    return (RECT){ 16, top, 454, top + 31 };
}

static void draw_filled_rect(HDC hdc, RECT r, COLORREF fill, COLORREF border) {
    HBRUSH br       = CreateSolidBrush(fill);
    HPEN pen        = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br  = SelectObject(hdc, br);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    (void)RoundRect(hdc, r.left, r.top, r.right, r.bottom, 8, 8);
    (void)SelectObject(hdc, old_br);
    (void)SelectObject(hdc, old_pen);
    (void)DeleteObject(br);
    (void)DeleteObject(pen);
}

static void draw_led_circle(HDC hdc, int cx, int cy, int radius, COLORREF color) {
    HBRUSH br       = CreateSolidBrush(color);
    HPEN pen        = CreatePen(PS_SOLID, 1, RGB(30, 35, 42));
    HGDIOBJ old_br  = SelectObject(hdc, br);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    (void)Ellipse(hdc, cx - radius, cy - radius, cx + radius, cy + radius);
    (void)SelectObject(hdc, old_br);
    (void)SelectObject(hdc, old_pen);
    (void)DeleteObject(br);
    (void)DeleteObject(pen);
}

/* Bounded, zero-malloc UTF-8 -> UTF-16 converter (with legacy ANSI uhura.txt fallback) */
static void utf8_to_wide_bounded(wchar_t *dst, size_t dst_cap, const char *utf8_src) {
    assert(dst != NULL);
    assert(dst_cap > 0U);
    dst[0] = L'\0';
    if ((utf8_src == NULL) || (utf8_src[0] == '\0')) {
        return;
    }

    int written = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        utf8_src,
        -1,
        dst,
        (int)dst_cap
    );
    if (written <= 0) {
        (void)MultiByteToWideChar(CP_ACP, 0U, utf8_src, -1, dst, (int)(dst_cap - 1U));
    }
    dst[dst_cap - 1U] = L'\0';
}

static void draw_utf8_text(HDC hdc, const char *utf8_text, RECT *rc, UINT format) {
    assert(rc != NULL);
    wchar_t wbuf[256];
    utf8_to_wide_bounded(wbuf, sizeof(wbuf) / sizeof(wbuf[0]), utf8_text);
    (void)DrawTextW(hdc, wbuf, -1, rc, format);
}

static void show_utf8_error_box(const char *utf8_msg, const char *utf8_title) {
    wchar_t wmsg[320];
    wchar_t wtitle[96];
    utf8_to_wide_bounded(wmsg, sizeof(wmsg) / sizeof(wmsg[0]), utf8_msg);
    utf8_to_wide_bounded(wtitle, sizeof(wtitle) / sizeof(wtitle[0]), utf8_title);
    (void)MessageBoxW(NULL, wmsg, wtitle, MB_OK | MB_ICONERROR);
}

static void draw_button_label(HDC hdc, RECT r, COLORREF bg, COLORREF fg, const char *text) {
    draw_filled_rect(hdc, r, bg, RGB(70, 80, 95));
    (void)SetTextColor(hdc, fg);
    RECT tr = { r.left + 6, r.top, r.right - 6, r.bottom };
    draw_utf8_text(hdc, text, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

/* Draws a rounded button or status box with two vertically centered single lines */
static void draw_two_line_box(HDC hdc, TwoLineBoxParams p) {
    draw_filled_rect(hdc, p.rect, p.bg, p.border);

    const int mid_y = (p.rect.top + p.rect.bottom) / 2;
    RECT top_rc = { p.rect.left + 10, mid_y - 21, p.rect.right - 10, mid_y };
    RECT sub_rc = { p.rect.left + 10, mid_y + 1,  p.rect.right - 10, mid_y + 21 };

    (void)SelectObject(hdc, p.title_font);
    (void)SetTextColor(hdc, p.title_fg);
    draw_utf8_text(
        hdc,
        p.title_text,
        &top_rc,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS
    );

    (void)SelectObject(hdc, p.sub_font);
    (void)SetTextColor(hdc, p.sub_fg);
    draw_utf8_text(
        hdc,
        p.sub_text,
        &sub_rc,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS
    );
}

/* =========================================================================
 * Messages fase 1b (docs/DESIGN_MESSAGES.md): shared core MessageService +
 * Windows UI (pulsing row, message list, tray balloon, flashing taskbar)
 * ========================================================================= */
static bool pt_in_rect(RECT r, int x, int y);
static COLORREF win_unanswered_colour(MonotonicTimeUs now);

static RECT rect_msg_all_seen_button(void) { return (RECT){ 330, 538, 454, 562 }; }

static RECT rect_msg_row(size_t i) {
    const int top = 570 + ((int)i * 28);
    return (RECT){ 16, top, 454, top + 24 };
}

static RECT rect_msg_reply(size_t i) {
    const RECT r = rect_msg_row(i);
    return (RECT){ r.right - 98, r.top + 2, r.right - 4, r.bottom - 2 };
}

static RECT rect_msg_delete(size_t i) {
    const RECT r = rect_msg_row(i);
    return (RECT){ r.right - 128, r.top + 2, r.right - 102, r.bottom - 2 };
}

/* "Everyone" when all configured peers are selected, else the selection */
static TargetPeerMask win_requested_targets(const WinAppRuntime_Owned *app) {
    const TargetPeerMask sel = IntercomCore_selected_targets(&app->core);
    const bool everyone = (app->core.configured_peers.bits != 0U) &&
                          (sel.bits == app->core.configured_peers.bits);
    return everyone ? TargetPeerMask_all() : sel;
}

/* EVERY talk path (Spreken, Welzijn, spatiebalk) goes through here, so every
 * answer counts for the conversation rule and talking stops playback */
static void win_set_ptt(WinAppRuntime_Owned *app, PttCommandParams cmd) {
    IntercomCore_set_ptt_command(&app->core, cmd);
    if (app->msgs != NULL) {
        MessageService_on_local_ptt(app->msgs, &app->core, (MessageLocalPttParams){
            .phase     = (cmd.button == PTT_PRESSED) ? LOCAL_TALK_STARTED : LOCAL_TALK_ENDED,
            .requested = win_requested_targets(app),
            .now       = win_monotonic_us(app)
        });
    }
}

static const char *win_peer_name(const WinAppRuntime_Owned *app, NodeId node) {
    StationId st = { .id = 0U };
    if ((IntercomCore_find_peer_by_node_id(&app->core, node, &st) == CORE_OK) && StationId_is_valid(st)) {
        return app->core.peers[st.id - 1U].name;
    }
    return "?";
}

static uint8_t win_message_count(const WinAppRuntime_Owned *app) {
    uint8_t n = 0U;
    MessageInfo info;
    while ((app->msgs != NULL) && MessageInbox_info_at(&app->msgs->inbox, n, &info)) {
        ++n;
    }
    return n;
}

/* Row i (0 = newest) -> inbox handle */
static bool win_message_handle_for_row(const WinAppRuntime_Owned *app, size_t row, MessageHandle *out) {
    const uint8_t n = win_message_count(app);
    if ((app->msgs == NULL) || (row >= (size_t)n)) {
        return false;
    }
    return MessageInbox_handle_at(&app->msgs->inbox, (uint8_t)((size_t)n - 1U - row), out);
}

static void win_tray_add(WinAppRuntime_Owned *app) {
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = app->hwnd;
    nid.uID              = (UINT)WIN_TRAY_ID;
    nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = (UINT)WM_UHURA_TRAY;
    nid.hIcon            = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    nid.uFlags          |= NIF_SHOWTIP; /* Version 4 hides the tooltip without it */
    utf8_to_wide_bounded(nid.szTip, sizeof(nid.szTip) / sizeof(nid.szTip[0]), "UHURA Intercom");
    app->tray_added = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    if (!app->tray_added) {
        app->tray_last_error = GetLastError();
        return;
    }
    /* Modern behaviour (Vista+): balloons become Windows 10/11 notifications */
    nid.uVersion = NOTIFYICON_VERSION_4;
    if (Shell_NotifyIconW(NIM_SETVERSION, &nid) == FALSE) {
        app->tray_last_error = GetLastError();
    }
}

static void win_tray_remove(WinAppRuntime_Owned *app) {
    if (!app->tray_added) {
        return;
    }
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd   = app->hwnd;
    nid.uID    = (UINT)WIN_TRAY_ID;
    (void)Shell_NotifyIconW(NIM_DELETE, &nid);
    app->tray_added = false;
}

/* Own notification window, bottom-right above the taskbar. Never takes the
 * focus (SW_SHOWNOACTIVATE + WS_EX_NOACTIVATE), so the space bar keeps working.
 * Stays until answered / "alles gezien" (action required), click = open UHURA. */
static void win_toast_show(WinAppRuntime_Owned *app, const char *title) {
    if (app->toast_hwnd == NULL) {
        return;
    }
    copy_str_safe(app->toast_title, sizeof(app->toast_title), title);
    RECT work = { 0, 0, 1280, 720 };
    (void)SystemParametersInfoW(SPI_GETWORKAREA, 0U, &work, 0U);
    (void)SetWindowPos(app->toast_hwnd, HWND_TOPMOST,
                       work.right - WIN_TOAST_W - WIN_TOAST_MARGIN,
                       work.bottom - WIN_TOAST_H - WIN_TOAST_MARGIN,
                       WIN_TOAST_W, WIN_TOAST_H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    (void)InvalidateRect(app->toast_hwnd, NULL, FALSE);
}

static void win_toast_hide(WinAppRuntime_Owned *app) {
    if ((app->toast_hwnd != NULL) && IsWindowVisible(app->toast_hwnd)) {
        (void)ShowWindow(app->toast_hwnd, SW_HIDE);
    }
}

static void win_toast_paint(HWND hwnd, const WinAppRuntime_Owned *app) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    (void)GetClientRect(hwnd, &rc);
    const MonotonicTimeUs now = win_monotonic_us(app);
    draw_filled_rect(hdc, rc, RGB(28, 22, 40), win_unanswered_colour(now));
    RECT inner = { rc.left + 2, rc.top + 2, rc.right - 2, rc.bottom - 2 };
    draw_filled_rect(hdc, inner, RGB(28, 22, 40), win_unanswered_colour(now));
    (void)SetBkMode(hdc, TRANSPARENT);
    draw_led_circle(hdc, 26, rc.bottom / 2, 9, win_unanswered_colour(now));
    (void)SelectObject(hdc, app->font_bold);
    (void)SetTextColor(hdc, RGB(255, 255, 255));
    RECT t1 = { 46, 10, rc.right - 10, 40 };
    draw_utf8_text(hdc, app->toast_title, &t1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    (void)SelectObject(hdc, app->font_body);
    (void)SetTextColor(hdc, RGB(216, 180, 254));
    RECT t2 = { 46, 42, rc.right - 10, rc.bottom - 8 };
    draw_utf8_text(hdc, "Wacht op antwoord \xC2\xB7 klik om UHURA te openen", &t2,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    (void)EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK uhura_toast_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        (void)SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    WinAppRuntime_Owned *app = (WinAppRuntime_Owned *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (app == NULL) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
    case WM_PAINT:
        win_toast_paint(hwnd, app);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONUP:
        app->toast_is_test = false;
        win_toast_hide(app);
        (void)ShowWindow(app->hwnd, SW_RESTORE);
        (void)SetForegroundWindow(app->hwnd);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* Someone new waits for an answer: one balloon + a flashing taskbar button
 * (until the window gets focus). Only names, never audio content. */
static void win_notify_unanswered(WinAppRuntime_Owned *app) {
    char names[96];
    names[0] = '\0';
    size_t used = 0U;
    for (uint8_t k = 0U; (app->msgs != NULL) && (k < (uint8_t)UHURA_INBOX_MAX_PEERS); ++k) {
        const InboxPeerState *p = &app->msgs->inbox.peers[k];
        if (!p->in_use || !p->unanswered) {
            continue;
        }
        const int w = snprintf(&names[used], sizeof(names) - used, "%s%s", (used > 0U) ? ", " : "",
                               win_peer_name(app, p->node));
        if ((w < 0) || ((size_t)w >= (sizeof(names) - used))) {
            break;
        }
        used += (size_t)w;
    }
    char title[96];
    (void)snprintf(title, sizeof(title), "%s probeerde je te bereiken", (used > 0U) ? names : "Iemand");

    if (app->tray_added) {
        NOTIFYICONDATAW nid;
        memset(&nid, 0, sizeof(nid));
        nid.cbSize      = sizeof(nid);
        nid.hWnd        = app->hwnd;
        nid.uID         = (UINT)WIN_TRAY_ID;
        nid.uFlags      = NIF_INFO;
        nid.dwInfoFlags = NIIF_INFO;
        utf8_to_wide_bounded(nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(nid.szInfoTitle[0]), title);
        utf8_to_wide_bounded(nid.szInfo, sizeof(nid.szInfo) / sizeof(nid.szInfo[0]),
                             "Wacht op antwoord. Klik om UHURA te openen: \xE2\x96\xB6 = luisteren, of praat terug.");
        if (Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE) {
            app->notify_sent += 1U;
        } else {
            app->notify_failed  += 1U;
            app->tray_last_error = GetLastError();
        }
    } else {
        app->notify_failed += 1U;
    }
    win_toast_show(app, title);

    FLASHWINFO fw;
    memset(&fw, 0, sizeof(fw));
    fw.cbSize  = sizeof(fw);
    fw.hwnd    = app->hwnd;
    fw.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;
    (void)FlashWindowEx(&fw);
}

static void win_play_result(WinAppRuntime_Owned *app, MessagePlayResult r) {
    if (r == MSG_PLAY_NONE) {
        DuplexGate_trigger_unreachable_chime(&app->core.duplex_gate); /* "bonk" */
    }
    (void)InvalidateRect(app->hwnd, NULL, FALSE);
}

/* Purple pulse for "waits for an answer" (same curve as the box LEDs) */
static COLORREF win_unanswered_colour(MonotonicTimeUs now) {
    const uint32_t lv = PanelLeds_pulse_level(now).level;
    return RGB((BYTE)((170U * lv) / 255U), 0, (BYTE)((255U * lv) / 255U));
}

static void format_age(char *dst, size_t cap, uint64_t age_us) {
    const uint64_t s = age_us / 1000000ULL;
    if (s < 60U) {
        (void)snprintf(dst, cap, "%u s", (unsigned)s);
    } else if (s < 3600U) {
        (void)snprintf(dst, cap, "%u min", (unsigned)(s / 60U));
    } else {
        (void)snprintf(dst, cap, "%u u", (unsigned)(s / 3600U));
    }
}

static void render_messages(HDC hdc, const WinAppRuntime_Owned *app, MonotonicTimeUs now) {
    (void)SelectObject(hdc, app->font_body);
    (void)SetTextColor(hdc, RGB(156, 163, 175));
    RECT hdr = { 16, 538, 324, 562 };
    if (app->msgs == NULL) {
        draw_utf8_text(hdc, "Berichten: niet beschikbaar (geheugen)", &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    const uint8_t n = win_message_count(app);
    const uint8_t waiting = MessageInbox_unanswered_count(&app->msgs->inbox);
    char hdr_txt[128];
    (void)snprintf(hdr_txt, sizeof(hdr_txt), "Berichten (%u)%s \xC2\xB7 melding %s %u/%u \xC2\xB7 F9",
                   (unsigned)n, (waiting > 0U) ? " \xC2\xB7 wacht!" : "",
                   app->tray_added ? "ok" : "GEEN ICOON", (unsigned)app->notify_sent,
                   (unsigned)(app->notify_sent + app->notify_failed));
    draw_utf8_text(hdc, hdr_txt, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    draw_button_label(hdc, rect_msg_all_seen_button(), RGB(51, 65, 85), RGB(255, 255, 255), "Alles gezien");

    const bool playing = MessageService_is_playing(app->msgs);
    for (size_t row = 0U; row < (size_t)WIN_MSG_ROWS; ++row) {
        MessageHandle h;
        MessageInfo info;
        const RECT r = rect_msg_row(row);
        if (!win_message_handle_for_row(app, row, &h) || !MessageInbox_info(&app->msgs->inbox, h, &info)) {
            if (row == 0U) {
                (void)SetTextColor(hdc, RGB(100, 116, 139));
                RECT er = r;
                draw_utf8_text(hdc, "(nog geen berichten)", &er, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            break;
        }
        const bool this_plays = playing && (h.index == app->msgs->player.handle.index) &&
                                (h.generation == app->msgs->player.handle.generation);
        const bool waits = MessageInbox_is_unanswered(&app->msgs->inbox, info.sender) && info.opener;
        draw_filled_rect(hdc, r, this_plays ? RGB(66, 56, 10) : RGB(31, 36, 45),
                         this_plays ? RGB(250, 204, 21) : (waits ? win_unanswered_colour(now) : RGB(55, 65, 81)));
        char age[24];
        format_age(age, sizeof(age), now.us - info.started.us);
        char line[160];
        (void)snprintf(line, sizeof(line), "%s %s \xC2\xB7 %u,%u s \xC2\xB7 %s geleden \xC2\xB7 %s%s",
                       this_plays ? "\xE2\x96\xA0" : "\xE2\x96\xB6", win_peer_name(app, info.sender),
                       (unsigned)(info.frames.count / 50U), (unsigned)((info.frames.count % 50U) / 5U), age,
                       info.heard ? "beluisterd" : "NIEUW", info.audio_available ? "" : " (audio weg)");
        (void)SetTextColor(hdc, info.heard ? RGB(148, 163, 184) : RGB(243, 244, 246));
        RECT tr = { r.left + 8, r.top, r.right - 132, r.bottom };
        draw_utf8_text(hdc, line, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_button_label(hdc, rect_msg_reply(row), RGB(22, 101, 52), RGB(255, 255, 255), "Houd: terug");
        draw_button_label(hdc, rect_msg_delete(row), RGB(80, 30, 30), RGB(255, 255, 255), "\xC3\x97");
    }
}

/* Click in the messages block; true when handled */
static bool win_messages_click(WinAppRuntime_Owned *app, int x, int y) {
    if (app->msgs == NULL) {
        return false;
    }
    if (pt_in_rect(rect_msg_all_seen_button(), x, y)) {
        MessageService_mark_all_seen(app->msgs);
        (void)InvalidateRect(app->hwnd, NULL, FALSE);
        return true;
    }
    for (size_t row = 0U; row < (size_t)WIN_MSG_ROWS; ++row) {
        MessageHandle h;
        MessageInfo info;
        if (!pt_in_rect(rect_msg_row(row), x, y) || !win_message_handle_for_row(app, row, &h) ||
            !MessageInbox_info(&app->msgs->inbox, h, &info)) {
            continue;
        }
        if (pt_in_rect(rect_msg_delete(row), x, y)) {
            /* [x]: gone at once, audio bytes wiped; a waiting person keeps pulsing */
            (void)MessageService_delete(app->msgs, h);
            (void)InvalidateRect(app->hwnd, NULL, FALSE);
            return true;
        }
        if (pt_in_rect(rect_msg_reply(row), x, y)) {
            /* Terugpraten: HOLD to talk to that person only (like a person button on
             * the box); release = listen (handle_mouse_up). Offline/unknown -> bonk. */
            StationId st = { .id = 0U };
            if ((IntercomCore_find_peer_by_node_id(&app->core, info.sender, &st) != CORE_OK) ||
                !StationId_is_valid(st) ||
                !IntercomCore_is_peer_online(&app->core, st, win_monotonic_us(app))) {
                DuplexGate_trigger_unreachable_chime(&app->core.duplex_gate);
                (void)InvalidateRect(app->hwnd, NULL, FALSE);
                return true;
            }
            IntercomCore_set_targets(&app->core, TargetPeerMask_from_station(st));
            app->held_button = HELD_BTN_NORMAL_PTT;
            (void)SetCapture(app->hwnd);
            win_set_ptt(app, (PttCommandParams){ .button = PTT_PRESSED, .call_kind = CALL_KIND_NORMAL_PTT });
            win_drain_tx(app);
            (void)InvalidateRect(app->hwnd, NULL, FALSE);
            return true;
        }
        win_play_result(app, MessageService_play(app->msgs, &app->core, h));
        return true;
    }
    return false;
}

static void render_intercom_panel(HDC hdc, RECT client, const WinAppRuntime_Owned *app) {
    HBRUSH bg_brush = CreateSolidBrush(RGB(22, 26, 33));
    (void)FillRect(hdc, &client, bg_brush);
    (void)DeleteObject(bg_brush);
    (void)SetBkMode(hdc, TRANSPARENT);

    const MonotonicTimeUs now   = win_monotonic_us(app);
    const DuplexState st        = DuplexGate_state(&app->core.duplex_gate);
    const bool mic_hot          = DuplexGate_is_mic_hot(&app->core.duplex_gate);
    const VolumePercent eff_vol = IntercomCore_effective_volume(&app->core);
    const bool emerg_vol        =
        (AudioDsp_playback_gain_mode(&app->core.audio_dsp) == GAIN_MODE_EMERGENCY_FULL);

    /* 1. Top Status & Privacy LED Banner */
    const RECT banner       = { 14, 12, 456, 72 };
    const COLORREF banner_bg = mic_hot ? RGB(185, 28, 28) : RGB(31, 41, 55);
    draw_filled_rect(hdc, banner, banner_bg, mic_hot ? RGB(248, 113, 113) : RGB(55, 65, 81));

    draw_led_circle(hdc, 36, 42, 10, mic_hot ? RGB(255, 80, 80) : RGB(34, 197, 94));

    (void)SelectObject(hdc, app->font_title);
    (void)SetTextColor(hdc, RGB(255, 255, 255));
    char status_line[96];
    if (st == DUPLEX_STATE_TRANSMITTING) {
        if (app->core.active_tx_call_kind == CALL_KIND_CARE_LISTEN) {
            (void)snprintf(status_line, sizeof(status_line), "WELZIJNS-OPROEP — SPREEK NU");
        } else {
            (void)snprintf(status_line, sizeof(status_line), "MICROFOON AAN — SPREEK NU");
        }
    } else if (st == DUPLEX_STATE_AUTO_REPLY_TX) {
        const uint16_t ticks = DuplexGate_auto_reply_remaining(&app->core.duplex_gate).count;
        const unsigned int secs =
            (unsigned int)((ticks + (uint16_t)(UHURA_FRAMES_PER_SECOND - 1U)) /
                           (uint16_t)UHURA_FRAMES_PER_SECOND);
        (void)snprintf(status_line, sizeof(status_line), "MIC OPEN (%u sec) — LUISTERT MEE", secs);
    } else {
        (void)snprintf(status_line, sizeof(status_line), "KLAAR OM TE LUISTEREN");
    }
    RECT st_rect = { 56, 16, 448, 44 };
    draw_utf8_text(hdc, status_line, &st_rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    const SbUplinkState sb_state = SwitchboardClient_uplink_state(&app->sb_client, now);
    const char *sb_sub_tag = "";
    if (sb_state == SB_UPLINK_ONLINE) {
        sb_sub_tag = "  |  SB: Verbonden";
    } else if (sb_state == SB_UPLINK_CONNECTING) {
        sb_sub_tag = "  |  SB: Verbinden...";
    }

    (void)SelectObject(hdc, app->font_body);
    (void)SetTextColor(hdc, emerg_vol ? RGB(253, 224, 71) : RGB(190, 200, 215));
    char sub_line[160];
    (void)snprintf(
        sub_line,
        sizeof(sub_line),
        "%s  (Kring: %s)%s  |  Vol: %u%%%s",
        app->local_name,
        app->primary_kring,
        sb_sub_tag,
        (unsigned int)eff_vol.pct,
        emerg_vol ? " (NOOD!)" : ""
    );
    RECT sub_rect = { 56, 43, 448, 68 };
    draw_utf8_text(hdc, sub_line, &sub_rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    /* 1b. NodeCode Bar + [Kopieer Code] Button */
    const RECT id_bar = { 16, 78, 340, 104 };
    draw_filled_rect(hdc, id_bar, RGB(28, 34, 44), RGB(48, 58, 74));
    (void)SelectObject(hdc, app->font_mono);
    (void)SetTextColor(hdc, RGB(147, 197, 253));
    char code_line[64];
    (void)snprintf(code_line, sizeof(code_line), "Mijn Code: %s", app->local_node_code.chars);
    RECT code_rc = { 24, 78, 336, 104 };
    draw_utf8_text(hdc, code_line, &code_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    (void)SelectObject(hdc, app->font_body);
    const bool just_copied = (now.us < app->copied_feedback_until.us);
    draw_button_label(
        hdc,
        rect_copy_code_button(),
        just_copied ? RGB(22, 101, 52) : RGB(51, 65, 85),
        RGB(255, 255, 255),
        just_copied ? "Gekopieerd!" : "Kopieer Code"
    );

    /* 2. Peer List Section */
    (void)SetTextColor(hdc, RGB(156, 163, 175));
    RECT hdr_lbl = { 16, 108, 454, 130 };
    draw_utf8_text(
        hdc,
        "Posten in Kring (klik = kies — Groen = Online, Geel = Geluid):",
        &hdr_lbl,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS
    );

    const TargetPeerMask selected = IntercomCore_selected_targets(&app->core);
    const TargetPeerMask talkers  = IntercomCore_active_talkers(&app->core);
    const TargetPeerMask audible  = IntercomCore_audible_talkers(&app->core);

    size_t row = 0U;
    for (uint8_t id = 1U; (id <= (uint8_t)UHURA_MAX_PEERS) && (row < 6U); ++id) {
        const PeerInfo *peer = &app->core.peers[id - 1U];
        if (!peer->is_configured) {
            continue;
        }
        const StationId sid  = { .id = id };
        const bool is_sel    = TargetPeerMask_contains(selected, sid);
        const bool is_online = IntercomCore_is_peer_online(&app->core, sid, now);
        const bool is_loud   = TargetPeerMask_contains(audible, sid);
        const bool is_stream = TargetPeerMask_contains(talkers, sid);

        const RECT pr         = rect_peer_row(row);
        const COLORREF row_bg = is_sel ? RGB(30, 58, 95) : RGB(31, 36, 45);
        const COLORREF row_bd =
            is_loud ? RGB(250, 204, 21) : (is_sel ? RGB(96, 165, 250) : RGB(55, 65, 81));
        draw_filled_rect(hdc, pr, row_bg, row_bd);

        const bool waits_for_me = (app->msgs != NULL) && MessageService_is_unanswered(app->msgs, peer->node_id);
        const bool msg_playing  = (app->msgs != NULL) && MessageService_is_playing(app->msgs) &&
                                  (MessageService_playing_node(app->msgs).val == peer->node_id.val);
        COLORREF left_led = is_online ? RGB(34, 197, 94) : RGB(75, 85, 99);
        if (msg_playing) {
            left_led = RGB(250, 204, 21);           /* Her message plays */
        } else if (waits_for_me) {
            left_led = win_unanswered_colour(now);  /* Pulsing purple: waits for an answer */
        }
        draw_led_circle(hdc, pr.left + 18, (pr.top + pr.bottom) / 2, waits_for_me ? 8 : 6, left_led);

        (void)SelectObject(hdc, app->font_bold);
        (void)SetTextColor(hdc, RGB(243, 244, 246));
        char row_txt[128];
        (void)snprintf(
            row_txt,
            sizeof(row_txt),
            "[%s]  #%u  %s%s",
            is_sel ? "X" : " ",
            (unsigned int)id,
            peer->name,
            waits_for_me ? "  \xE2\x80\x94 wacht op antwoord"
                         : ((peer->listen_perm == LISTEN_PERM_ALLOWED) ? "  (Mag 30s luisteren)" : "")
        );
        RECT name_r = { pr.left + 34, pr.top, pr.right - 115, pr.bottom };
        draw_utf8_text(hdc, row_txt, &name_r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        draw_led_circle(
            hdc,
            pr.right - 95,
            (pr.top + pr.bottom) / 2,
            6,
            is_loud ? RGB(250, 204, 21) : (is_stream ? RGB(14, 165, 233) : RGB(55, 65, 81))
        );
        (void)SelectObject(hdc, app->font_body);
        (void)SetTextColor(hdc, is_loud ? RGB(253, 224, 71) : RGB(148, 163, 184));
        const SbPeerPathKind pkind = SwitchboardClient_active_path(&app->sb_client, sid, now);
        const char *online_lbl = "Online";
        if (pkind == SB_PATH_DIRECT_LAN) {
            online_lbl = "LAN";
        } else if (pkind == SB_PATH_DIRECT_WAN) {
            online_lbl = "Direct";
        } else if (pkind == SB_PATH_RELAY_WAN) {
            online_lbl = "Relay";
        }
        RECT act_r = { pr.right - 82, pr.top, pr.right - 8, pr.bottom };
        draw_utf8_text(
            hdc,
            is_loud ? "GELUID!" : (is_stream ? "Luistert.." : (is_online ? online_lbl : "Offline")),
            &act_r,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE
        );

        row += 1U;
    }

    if (row == 0U) {
        const RECT empty_rc = { 16, 136, 454, 194 };
        const char *wait_title = "100% Off-Grid Lokale Modus";
        char wait_sub[160];
        if (sb_state == SB_UPLINK_ONLINE) {
            wait_title = "Verbonden met Switchboard";
            (void)snprintf(
                wait_sub,
                sizeof(wait_sub),
                "Wachten op andere posten in kring '%s'...",
                app->primary_kring
            );
        } else if (sb_state == SB_UPLINK_CONNECTING) {
            wait_title = "Verbinden met Switchboard...";
            (void)snprintf(
                wait_sub,
                sizeof(wait_sub),
                "Ondertussen zoeken op Wi-Fi / LAN in kring '%s'...",
                app->primary_kring
            );
        } else {
            (void)snprintf(
                wait_sub,
                sizeof(wait_sub),
                "Zoeken naar posten op het lokale netwerk in kring '%s'...",
                app->primary_kring
            );
        }
        draw_two_line_box(hdc, (TwoLineBoxParams){
            .rect       = empty_rc,
            .bg         = RGB(28, 33, 42),
            .border     = RGB(48, 58, 74),
            .title_fg   = RGB(226, 232, 240),
            .sub_fg     = RGB(148, 163, 184),
            .title_font = app->font_bold,
            .sub_font   = app->font_body,
            .title_text = wait_title,
            .sub_text   = wait_sub
        });
    }

    /* 3. Big Action Buttons (Two-Line Unclipped Layout) */
    const bool normal_active =
        (st == DUPLEX_STATE_TRANSMITTING) &&
        (app->core.active_tx_call_kind == CALL_KIND_NORMAL_PTT);
    const bool care_active =
        (st == DUPLEX_STATE_TRANSMITTING) &&
        (app->core.active_tx_call_kind == CALL_KIND_CARE_LISTEN);

    draw_two_line_box(hdc, (TwoLineBoxParams){
        .rect       = rect_talk_button(),
        .bg         = normal_active ? RGB(220, 38, 38) : RGB(22, 101, 52),
        .border     = normal_active ? RGB(248, 113, 113) : RGB(70, 120, 88),
        .title_fg   = RGB(255, 255, 255),
        .sub_fg     = normal_active ? RGB(254, 226, 226) : RGB(209, 250, 229),
        .title_font = app->font_bold,
        .sub_font   = app->font_body,
        .title_text = normal_active ? ">>> BEZIG MET SPREKEN <<<"
                                    : "HOUD INGEDRUKT OM TE SPREKEN",
        .sub_text   = normal_active ? "Laat muisknop of Spatiebalk los om te luisteren"
                                    : "Houd muisknop of Spatiebalk vast — loslaten = luisteren"
    });

    draw_two_line_box(hdc, (TwoLineBoxParams){
        .rect       = rect_care_button(),
        .bg         = care_active ? RGB(220, 38, 38) : RGB(180, 83, 9),
        .border     = care_active ? RGB(248, 113, 113) : RGB(217, 119, 6),
        .title_fg   = RGB(255, 255, 255),
        .sub_fg     = care_active ? RGB(254, 226, 226) : RGB(254, 243, 199),
        .title_font = app->font_bold,
        .sub_font   = app->font_body,
        .title_text = care_active ? ">>> WELZIJNS-OPROEP ACTIEF <<<"
                                  : "WELZIJNS-OPROEP  (Noodvolume + 30s Luisteren)",
        .sub_text   = care_active ? "Laat los om 30 seconden gevoelig mee te luisteren"
                                  : "Houd ingedrukt om te roepen — opent 30s microfoon"
    });

    /* 4. Bottom Utility Buttons */
    (void)SelectObject(hdc, app->font_body);
    draw_button_label(
        hdc,
        rect_stop_mic_button(),
        RGB(63, 63, 70),
        RGB(255, 255, 255),
        "Stop 30s Mic"
    );
    draw_button_label(
        hdc,
        rect_vol_down_button(),
        RGB(51, 65, 85),
        RGB(255, 255, 255),
        "Vol -"
    );
    draw_button_label(
        hdc,
        rect_vol_up_button(),
        RGB(51, 65, 85),
        RGB(255, 255, 255),
        "Vol +"
    );
    draw_button_label(
        hdc,
        rect_all_call_button(),
        RGB(51, 65, 85),
        RGB(255, 255, 255),
        "Iedereen"
    );

    /* 5. Messages (fase 1b) */
    render_messages(hdc, app, now);
}

static bool pt_in_rect(RECT r, int x, int y) {
    return (x >= r.left) && (x < r.right) && (y >= r.top) && (y < r.bottom);
}

static void handle_mouse_down(HWND hwnd, WinAppRuntime_Owned *app, int x, int y) {
    if (win_messages_click(app, x, y)) {
        return;
    }
    if (pt_in_rect(rect_copy_code_button(), x, y)) {
        copy_node_code_to_clipboard(hwnd, app->local_node_code.chars);
        app->copied_feedback_until = (MonotonicTimeUs){
            .us = win_monotonic_us(app).us + 1500000ULL
        };
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    if (pt_in_rect(rect_talk_button(), x, y)) {
        app->held_button = HELD_BTN_NORMAL_PTT;
        (void)SetCapture(hwnd);
        win_set_ptt(app, (PttCommandParams){ .button = PTT_PRESSED, .call_kind = CALL_KIND_NORMAL_PTT });
        win_drain_tx(app);
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    if (pt_in_rect(rect_care_button(), x, y)) {
        app->held_button = HELD_BTN_CARE_PTT;
        (void)SetCapture(hwnd);
        win_set_ptt(app, (PttCommandParams){ .button = PTT_PRESSED, .call_kind = CALL_KIND_CARE_LISTEN });
        win_drain_tx(app);
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    if (pt_in_rect(rect_stop_mic_button(), x, y)) {
        IntercomCore_abort_care_listen(&app->core);
        win_drain_tx(app);
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    if (pt_in_rect(rect_vol_down_button(), x, y)) {
        const int cur = (int)AudioDsp_user_volume(&app->core.audio_dsp).pct;
        const int nxt = (cur >= 10) ? (cur - 10) : 0;
        IntercomCore_set_user_volume(&app->core, (VolumePercent){ .pct = (uint8_t)nxt });
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    if (pt_in_rect(rect_vol_up_button(), x, y)) {
        const int cur = (int)AudioDsp_user_volume(&app->core.audio_dsp).pct;
        const int nxt = (cur <= 90) ? (cur + 10) : 100;
        IntercomCore_set_user_volume(&app->core, (VolumePercent){ .pct = (uint8_t)nxt });
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    if (pt_in_rect(rect_all_call_button(), x, y)) {
        IntercomCore_set_targets(&app->core, TargetPeerMask_all());
        (void)InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    size_t row = 0U;
    for (uint8_t id = 1U; (id <= (uint8_t)UHURA_MAX_PEERS) && (row < 6U); ++id) {
        if (!app->core.peers[id - 1U].is_configured) {
            continue;
        }
        if (pt_in_rect(rect_peer_row(row), x, y)) {
            const StationId sid       = { .id = id };
            const TargetPeerMask cur  = IntercomCore_selected_targets(&app->core);
            const TargetPeerMask next = TargetPeerMask_contains(cur, sid)
                                        ? TargetPeerMask_without_station(cur, sid)
                                        : TargetPeerMask_with_station(cur, sid);
            IntercomCore_set_targets(&app->core, next);
            (void)InvalidateRect(hwnd, NULL, FALSE);
            return;
        }
        row += 1U;
    }
}

static void handle_mouse_up(HWND hwnd, WinAppRuntime_Owned *app) {
    if (app->held_button != HELD_BTN_NONE) {
        const CallKind kind = (app->held_button == HELD_BTN_CARE_PTT)
                              ? CALL_KIND_CARE_LISTEN
                              : CALL_KIND_NORMAL_PTT;
        app->held_button = HELD_BTN_NONE;
        (void)ReleaseCapture();
        win_set_ptt(app, (PttCommandParams){ .button = PTT_RELEASED, .call_kind = kind });
        win_drain_tx(app);
        (void)InvalidateRect(hwnd, NULL, FALSE);
    }
}

static void on_periodic_timer(HWND hwnd, WinAppRuntime_Owned *app) {
    const MonotonicTimeUs now = win_monotonic_us(app);

    /* 1. Poll incoming Off-Grid LAN Discovery beacons (UDP port 4710) */
    WinLanDiscovery_poll_rx(
        &app->discovery,
        make_win_beacon_params(app),
        &app->core,
        &app->udp,
        &app->sb_client,
        now
    );

    /* 2. Drain incoming Switchboard replies OR 'UHUR' v2 encrypted datagrams */
    for (size_t i = 0U; i < 32U; ++i) {
        SbWirePacket_Owned rx_pkt = {0};
        SbUdpEndpoint rx_src      = {0};
        StationId hinted_slot     = { .id = 0U };
        const WinHalError rx_err  = WinUdpTransport_recv_any(&app->udp, &rx_pkt, &rx_src, &hinted_slot);
        if (rx_err == WIN_HAL_ERR_WOULD_BLOCK) {
            break;
        }
        if ((rx_err != WIN_HAL_OK) || !rx_pkt.is_valid) {
            continue;
        }

        if (SwitchboardClient_has_servers(&app->sb_client)) {
            const bool consumed = SwitchboardClient_try_consume_control_rx(
                &app->sb_client,
                &app->core,
                (SbClientRxParams){
                    .source_endpoint = rx_src,
                    .raw_datagram    = SbWirePacket_loan(&rx_pkt),
                    .reply_nonces    = win_draw_sb_nonces(),
                    .now             = now
                }
            );
            if (consumed) {
                (void)InvalidateRect(hwnd, NULL, FALSE);
                continue;
            }
        }

        IntercomCore_on_rx_datagram(
            &app->core,
            (IntercomRxDatagramParams){
                .raw_datagram  = SbWirePacket_loan(&rx_pkt),
                .now           = now,
                .hinted_sender = hinted_slot
            }
        );

        if (StationId_is_valid(app->core.last_rx_verified_sender)) {
            SwitchboardClient_note_verified_v2_rx(&app->sb_client, (SbClientVerifiedRxParams){
                .slot            = app->core.last_rx_verified_sender,
                .source_endpoint = rx_src,
                .now             = now
            });
        }
    }
    win_drain_tx(app);

    /* Synchronize physical Windows microphone on-demand with DuplexGate mic-hot state */
    const bool mic_should_be_open = DuplexGate_is_mic_hot(&app->core.duplex_gate);
    WinAudioHal_set_mic_active(&app->audio, mic_should_be_open);

    /* 3. Run exact 20.00 ms audio ticks locked to QueryPerformanceCounter */
    size_t ticks_ran = 0U;
    while ((now.us >= app->next_tick_us) && (ticks_ran < 4U)) {
        app->next_tick_us += (uint64_t)WIN_FRAME_STEP_US;
        ticks_ran += 1U;

        PcmFrame_Owned mic_frame = {0};
        if (app->audio.mode == WIN_AUDIO_SYNTH_NO_HW) {
            fill_win_synth_mic(app, &mic_frame);
        } else if (SpscPcmRing_pop_move(&app->audio.capture_ring, &mic_frame) != RING_OK) {
            PcmFrame_init_silence(&mic_frame);
        }

        PcmFrame_Owned spk_frame = {0};
        IntercomCore_tick_frame(
            &app->core,
            (IntercomTickParams){ .mic_pcm = PcmFrame_loan(&mic_frame), .now = now },
            &spk_frame
        );

        if ((app->msgs != NULL) && (app->toast_hwnd != NULL) && IsWindowVisible(app->toast_hwnd)) {
            if (!app->toast_is_test && (MessageInbox_unanswered_count(&app->msgs->inbox) == 0U)) {
                win_toast_hide(app);  /* Answered or "alles gezien" */
            } else if ((app->ui_refresh_div % 5U) == 0U) {
                (void)InvalidateRect(app->toast_hwnd, NULL, FALSE); /* Pulse */
            }
        }
        if (app->msgs != NULL) {
            /* Received talks -> inbox, deadlines, playback mixed in (live always wins) */
            const MessageServiceTickResult mr = MessageService_after_tick(app->msgs, &app->core, now, &spk_frame);
            if (mr.became_unanswered) {
                app->toast_is_test = false;
                win_notify_unanswered(app);
            }
            if (mr.playback_finished) {
                (void)InvalidateRect(hwnd, NULL, FALSE);
            }
        }

        if (app->audio.has_playback_hw) {
            (void)SpscPcmRing_push_move(&app->audio.playback_ring, &spk_frame);
        }

        win_drain_tx(app);
    }

    /* 4. Broadcast encrypted Multi-NIC LAN Discovery beacon every 5 seconds */
    if ((now.us >= app->last_beacon_tx.us) &&
        ((now.us - app->last_beacon_tx.us) >= (uint64_t)UHURA_LAN_BEACON_INTERVAL_US)) {
        app->last_beacon_tx = now;
        WinLanDiscovery_broadcast_beacons(&app->discovery, make_win_beacon_params(app));
    }

    if (ticks_ran > 0U) {
        /* 5. Periodic Switchboard keepalive / Dual-VPS failover check (~500 ms) */
        app->sb_tick_div += (uint32_t)ticks_ran;
        if ((app->sb_tick_div >= 25U) && SwitchboardClient_has_servers(&app->sb_client)) {
            app->sb_tick_div = 0U;
            SwitchboardClient_tick(&app->sb_client, (SbClientTickParams){
                .nonces = win_draw_sb_nonces(),
                .now    = now
            });
            win_drain_tx(app);
        }

        app->ui_refresh_div += (uint32_t)ticks_ran;
        if (app->ui_refresh_div >= 5U) {
            app->ui_refresh_div = 0U;
            (void)InvalidateRect(hwnd, NULL, FALSE);
        }
    }

    if ((now.us > app->next_tick_us) && ((now.us - app->next_tick_us) > 100000ULL)) {
        app->next_tick_us = now.us + (uint64_t)WIN_FRAME_STEP_US;
    }
}

static LRESULT CALLBACK uhura_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        (void)SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    WinAppRuntime_Owned *app = (WinAppRuntime_Owned *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (app == NULL) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    switch (msg) {
    case WM_TIMER:
        on_periodic_timer(hwnd, app);
        return 0;

    case WM_LBUTTONDOWN:
        handle_mouse_down(hwnd, app, (int)(short)LOWORD((DWORD)lp), (int)(short)HIWORD((DWORD)lp));
        return 0;

    case WM_LBUTTONUP:
        handle_mouse_up(hwnd, app);
        return 0;

    case WM_KEYDOWN:
        if ((wp == VK_SPACE) && !app->space_ptt_held) {
            app->space_ptt_held = true;
            win_set_ptt(app, (PttCommandParams){ .button = PTT_PRESSED, .call_kind = CALL_KIND_NORMAL_PTT });
            win_drain_tx(app);
            (void)InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == VK_F9) {
            app->toast_is_test = true;  /* Diagnostics: stays until clicked */
            win_notify_unanswered(app);
            (void)InvalidateRect(hwnd, NULL, FALSE);
        } else if ((wp == 'M') && (app->msgs != NULL)) {
            if (GetKeyState(VK_SHIFT) < 0) {
                MessageService_mark_all_seen(app->msgs);        /* Shift+M = alles gezien */
                (void)InvalidateRect(hwnd, NULL, FALSE);
            } else {
                win_play_result(app, MessageService_play_next(app->msgs, &app->core, NULL));
            }
        } else if ((wp == 'X') || (wp == VK_ESCAPE)) {
            IntercomCore_abort_care_listen(&app->core);
            win_drain_tx(app);
            (void)InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_KEYUP:
        if ((wp == VK_SPACE) && app->space_ptt_held) {
            app->space_ptt_held = false;
            win_set_ptt(app, (PttCommandParams){ .button = PTT_RELEASED, .call_kind = CALL_KIND_NORMAL_PTT });
            win_drain_tx(app);
            (void)InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        (void)GetClientRect(hwnd, &rc);
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;

        HDC mem_dc    = CreateCompatibleDC(hdc);
        HBITMAP bmp   = CreateCompatibleBitmap(hdc, w, h);
        HGDIOBJ old_b = SelectObject(mem_dc, bmp);

        render_intercom_panel(mem_dc, rc, app);
        (void)BitBlt(hdc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);

        (void)SelectObject(mem_dc, old_b);
        (void)DeleteObject(bmp);
        (void)DeleteDC(mem_dc);
        (void)EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_UHURA_TRAY:
        if ((LOWORD(lp) == NIN_BALLOONUSERCLICK) || (LOWORD(lp) == NIN_SELECT) ||
            (LOWORD(lp) == WM_LBUTTONUP)) {
            (void)ShowWindow(hwnd, SW_RESTORE);
            (void)SetForegroundWindow(hwnd);
        }
        return 0;

    case WM_DESTROY:
        win_tray_remove(app);
        (void)KillTimer(hwnd, (UINT_PTR)WIN_TIMER_ID);
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)lpCmdLine;

    StartupConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.bind_port      = (UdpPort){ .port = 4711U };
    cfg.initial_volume = (VolumePercent){ .pct = 80U };
    cfg.chime_mode     = CHIME_ENABLED;
    cfg.audio_mode     = WIN_AUDIO_HARDWARE;
    copy_str_safe(cfg.bind_ip, sizeof(cfg.bind_ip), "0.0.0.0");

    /* Default station name to Windows computer name (e.g. "WIN11-PC") if no uhura.txt */
    char comp_name[64] = {0};
    DWORD comp_len     = (DWORD)(sizeof(comp_name) - 1U);
    if ((GetComputerNameA(comp_name, &comp_len) != 0) && (comp_name[0] != '\0')) {
        copy_str_safe(cfg.local_name, sizeof(cfg.local_name), comp_name);
    } else {
        copy_str_safe(cfg.local_name, sizeof(cfg.local_name), "Win11-Post");
    }

    /* 1. Load optional uhura.txt from same folder as uhura.exe */
    load_uhura_txt_next_to_exe(&cfg);

    /* 2. Apply optional CLI overrides */
    for (int i = 1; i < __argc; ++i) {
        const char *arg  = __argv[i];
        uint16_t tmp_u16 = 0U;
        if ((strcmp(arg, "--name") == 0) && ((i + 1) < __argc)) {
            copy_str_safe(cfg.local_name, sizeof(cfg.local_name), __argv[++i]);
        } else if ((strcmp(arg, "--kring") == 0) && ((i + 1) < __argc)) {
            add_kring_to_cfg(&cfg, __argv[++i]);
        } else if ((strcmp(arg, "--server") == 0) && ((i + 1) < __argc)) {
            append_server_specs_to_cfg(&cfg, __argv[++i]);
        } else if ((strcmp(arg, "--keyfile") == 0) && ((i + 1) < __argc)) {
            copy_str_safe(cfg.keyfile_path, sizeof(cfg.keyfile_path), __argv[++i]);
        } else if ((strcmp(arg, "--bind") == 0) && ((i + 1) < __argc)) {
            copy_str_safe(cfg.bind_ip, sizeof(cfg.bind_ip), __argv[++i]);
        } else if ((strcmp(arg, "--port") == 0) && ((i + 1) < __argc)) {
            if (parse_u16_str(__argv[++i], &tmp_u16) && (tmp_u16 > 0U)) {
                cfg.bind_port.port = tmp_u16;
            }
        } else if ((strcmp(arg, "--volume") == 0) && ((i + 1) < __argc)) {
            if (parse_u16_str(__argv[++i], &tmp_u16) && (tmp_u16 <= 100U)) {
                cfg.initial_volume.pct = (uint8_t)tmp_u16;
            }
        } else if ((strcmp(arg, "--allow-listen") == 0) && ((i + 1) < __argc)) {
            append_allow_listen_codes(&cfg, __argv[++i]);
        } else if (strcmp(arg, "--no-chime") == 0) {
            cfg.chime_mode = CHIME_DISABLED;
        } else if (strcmp(arg, "--no-audio") == 0) {
            cfg.audio_mode = WIN_AUDIO_SYNTH_NO_HW;
        }
    }

    WinAppRuntime_Owned app;
    memset(&app, 0, sizeof(app));
    (void)QueryPerformanceFrequency(&app.qpc_freq);
    copy_str_safe(app.local_name, sizeof(app.local_name), cfg.local_name);
    app.bind_port = cfg.bind_port;
    KringKeyring_init(&app.keyring);

    if (cfg.kring_count == 0U) {
        copy_str_safe(app.primary_kring, sizeof(app.primary_kring), "thuis");
        (void)KringKeyring_add_kring(
            &app.keyring,
            (ByteSlice_Loaned){ .data = (const uint8_t *)"thuis", .len = 5U }
        );
    } else {
        copy_str_safe(app.primary_kring, sizeof(app.primary_kring), cfg.kringen[0]);
        for (uint8_t k = 0U; k < cfg.kring_count; ++k) {
            (void)KringKeyring_add_kring(
                &app.keyring,
                (ByteSlice_Loaned){
                    .data = (const uint8_t *)cfg.kringen[k],
                    .len  = strlen(cfg.kringen[k])
                }
            );
        }
    }

    NodeKeypair_Owned loaded_kp = {0};
    if ((WinCryptoHal_load_or_create_identity(cfg.keyfile_path, &loaded_kp) != WIN_HAL_OK) ||
        (WinCryptoHal_random_boot_salt(&app.local_boot_salt) != WIN_HAL_OK)) {
        show_utf8_error_box(
            "Kon UHURA sleutelbestand (uhura_node.key) niet laden of aanmaken.",
            "UHURA Beveiligingsfout"
        );
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    app.local_node_id   = loaded_kp.node_id;
    app.local_pubkey    = loaded_kp.public_key;
    app.local_node_code = CryptoIdentity_format_node_code(app.local_node_id);

    if (IntercomCore_init(
            &app.core,
            (IntercomConfigParams){
                .local_station   = { .id = 1U },
                .opus_bitrate    = { .bps = (uint32_t)UHURA_DEFAULT_BITRATE_BPS },
                .fec_mode        = FEC_ENABLED,
                .jitter_prefetch = { .count = (uint16_t)UHURA_DEFAULT_PREFETCH_SLOTS },
                .hangover_frames = { .count = (uint16_t)UHURA_DEFAULT_HANGOVER_FRAMES },
                .chime_mode      = cfg.chime_mode
            }
        ) != CORE_OK) {
        NodeKeypair_wipe(&loaded_kp);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    if (IntercomCore_enable_crypto(&app.core, &loaded_kp, app.local_boot_salt) != CORE_OK) {
        NodeKeypair_wipe(&loaded_kp);
        IntercomCore_wipe(&app.core);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }
    IntercomCore_set_user_volume(&app.core, cfg.initial_volume);

    for (size_t i = 0U; i < cfg.allow_listen_node_count; ++i) {
        (void)IntercomCore_set_node_listen_permission(
            &app.core,
            (NodeListenPermissionParams){
                .peer_node_id = cfg.allow_listen_nodes[i],
                .permission   = LISTEN_PERM_ALLOWED
            }
        );
    }

    if (WinUdpTransport_open(
            &app.udp,
            (WinUdpBindParams){ .bind_ip = cfg.bind_ip, .bind_port = cfg.bind_port }
        ) != WIN_HAL_OK) {
        char msg[160];
        (void)snprintf(
            msg,
            sizeof(msg),
            "Kon UDP-poort %u niet openen (draait uhura.exe al op deze poort?).",
            (unsigned int)cfg.bind_port.port
        );
        show_utf8_error_box(msg, "UHURA Netwerkfout");
        IntercomCore_wipe(&app.core);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    (void)WinLanDiscovery_open(&app.discovery);
    app.last_beacon_tx = win_monotonic_us(&app);
    WinLanDiscovery_broadcast_beacons(&app.discovery, make_win_beacon_params(&app));

    Ipv4BigEndian win_hint_ip = { .addr_be = 0U };
    if (app.discovery.is_open && (app.discovery.iface_count > 0U)) {
        win_hint_ip.addr_be = ntohl(app.discovery.ifaces[0].iface_addr.s_addr);
    }

    /* Initialize SwitchboardClient AFTER WSAStartup (inside WinUdpTransport_open) */
    SwitchboardClient_init(&app.sb_client, (SbClientInitParams){
        .local_node_id   = app.local_node_id,
        .local_pubkey    = app.local_pubkey,
        .local_boot_salt = app.local_boot_salt,
        .local_lan_hint  = { .ip = win_hint_ip, .port = cfg.bind_port },
        .station_name    = app.local_name
    });
    if (cfg.kring_count == 0U) {
        (void)SwitchboardClient_add_kring(
            &app.sb_client,
            (ByteSlice_Loaned){ .data = (const uint8_t *)"thuis", .len = 5U }
        );
    } else {
        for (uint8_t k = 0U; k < cfg.kring_count; ++k) {
            (void)SwitchboardClient_add_kring(
                &app.sb_client,
                (ByteSlice_Loaned){
                    .data = (const uint8_t *)cfg.kringen[k],
                    .len  = strlen(cfg.kringen[k])
                }
            );
        }
    }
    for (uint8_t s = 0U; s < cfg.server_count; ++s) {
        SbUdpEndpoint srv_ep = {0};
        if (WinUdpTransport_resolve_server_spec(cfg.servers[s], &srv_ep) == WIN_HAL_OK) {
            const bool same_local_port =
                (srv_ep.port.port == cfg.bind_port.port) &&
                is_win_local_nic_ipv4(&app.discovery, srv_ep.ip);
            const SbClientError add_err = SwitchboardClient_add_server(&app.sb_client, srv_ep);
            if (same_local_port || (add_err == SB_CLI_ERR_SELF_ENDPOINT)) {
                const unsigned int suggested_port =
                    (cfg.bind_port.port < 65535U) ? ((unsigned int)cfg.bind_port.port + 1U) : 4712U;
                char msg[240];
                (void)snprintf(
                    msg,
                    sizeof(msg),
                    "Switchboard-server '%s' wijst naar dezelfde UDP-poort (%u) op deze eigen pc (self-loop!).\n\n"
                    "Zet in uhura.txt bijv.: port = %u",
                    cfg.servers[s],
                    (unsigned int)cfg.bind_port.port,
                    suggested_port
                );
                show_utf8_error_box(msg, "UHURA Poortconflict");
                WinLanDiscovery_close(&app.discovery);
                WinUdpTransport_close(&app.udp);
                SwitchboardClient_wipe(&app.sb_client);
                IntercomCore_wipe(&app.core);
                KringKeyring_wipe(&app.keyring);
                return 1;
            }
        }
    }
    if (SwitchboardClient_has_servers(&app.sb_client)) {
        SwitchboardClient_tick(&app.sb_client, (SbClientTickParams){
            .nonces = win_draw_sb_nonces(),
            .now    = app.last_beacon_tx
        });
        win_drain_tx(&app);
    }

    (void)timeBeginPeriod(1U);
    (void)WinAudioHal_open_and_start(&app.audio, (WinAudioConfigParams){ .mode = cfg.audio_mode });

    app.font_title = CreateFontW(
        -19, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    app.font_bold = CreateFontW(
        -15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    app.font_body = CreateFontW(
        -14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    app.font_mono = CreateFontW(
        -13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        FIXED_PITCH | FF_MODERN, L"Consolas"
    );

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = (UINT)sizeof(wc);
    wc.lpfnWndProc   = uhura_wnd_proc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
    wc.lpszClassName = L"UhuraIntercomWinClass";
    (void)RegisterClassExW(&wc);

    RECT win_rc       = { 0, 0, WIN_UI_WIDTH, WIN_UI_HEIGHT };
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    (void)AdjustWindowRect(&win_rc, style, FALSE);

    wchar_t w_local_name[64];
    wchar_t w_primary_kring[64];
    utf8_to_wide_bounded(w_local_name, sizeof(w_local_name) / sizeof(w_local_name[0]), app.local_name);
    utf8_to_wide_bounded(w_primary_kring, sizeof(w_primary_kring) / sizeof(w_primary_kring[0]), app.primary_kring);

    wchar_t title_w[160];
    (void)_snwprintf(
        title_w,
        sizeof(title_w) / sizeof(title_w[0]),
        L"UHURA Intercom \x2014 %ls (Kring: %ls)",
        w_local_name,
        w_primary_kring
    );

    /* Messages fase 1b: the arena is allocated ONCE here (Rule 1: start-up arena) */
    app.msgs = (MessageService_Owned *)VirtualAlloc(NULL, sizeof(MessageService_Owned),
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if ((app.msgs != NULL) &&
        (MessageService_init(app.msgs, (MessageInboxConfigParams){
            .unanswered_after    = { .ms = UHURA_INBOX_DEFAULT_UNANSWERED_MS },
            .conversation_window = { .ms = UHURA_INBOX_DEFAULT_CONVERSATION_MS },
            .heard_expiry        = { .ms = UHURA_INBOX_DEFAULT_HEARD_EXPIRY_MS } }) != CODEC_OK)) {
        (void)VirtualFree(app.msgs, 0U, MEM_RELEASE);
        app.msgs = NULL; /* Intercom works on without messages */
    }

    app.next_tick_us   = win_monotonic_us(&app).us + (uint64_t)WIN_FRAME_STEP_US;
    app.net_rx_event   = WSA_INVALID_EVENT;

    app.hwnd = CreateWindowExW(
        0U,
        wc.lpszClassName,
        title_w,
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        win_rc.right - win_rc.left,
        win_rc.bottom - win_rc.top,
        NULL,
        NULL,
        hInstance,
        &app
    );

    if (app.hwnd == NULL) {
        if (app.msgs != NULL) {
            (void)VirtualFree(app.msgs, 0U, MEM_RELEASE);
        }
        WinAudioHal_stop_and_close(&app.audio);
        (void)timeEndPeriod(1U);
        WinLanDiscovery_close(&app.discovery);
        WinUdpTransport_close(&app.udp);
        SwitchboardClient_wipe(&app.sb_client);
        IntercomCore_wipe(&app.core);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    /* High-resolution kernel timer (< 0.5 ms jitter) + immediate Winsock RX wakeup */
    app.tick_timer_event = CreateWaitableTimerExW(
        NULL,
        NULL,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS
    );
    if (app.tick_timer_event == NULL) {
        app.tick_timer_event = CreateWaitableTimerW(NULL, FALSE, NULL);
    }
    if (app.tick_timer_event != NULL) {
        LARGE_INTEGER due_now;
        due_now.QuadPart = -10000LL; /* First wakeup in 1 ms */
        (void)SetWaitableTimer(
            app.tick_timer_event,
            &due_now,
            (LONG)WIN_POLL_TIMER_MS,
            NULL,
            NULL,
            FALSE
        );
    }

    app.net_rx_event = WSACreateEvent();
    if (app.net_rx_event != WSA_INVALID_EVENT) {
        (void)WSAEventSelect(app.udp.sock.handle, app.net_rx_event, FD_READ);
    }

    (void)SetTimer(app.hwnd, (UINT_PTR)WIN_TIMER_ID, (UINT)WIN_TIMER_MS, NULL);
    win_tray_add(&app);

    WNDCLASSEXW twc;
    memset(&twc, 0, sizeof(twc));
    twc.cbSize        = (UINT)sizeof(twc);
    twc.lpfnWndProc   = uhura_toast_proc;
    twc.hInstance     = hInstance;
    twc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_HAND);
    twc.lpszClassName = L"UhuraToastWinClass";
    (void)RegisterClassExW(&twc);
    app.toast_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        twc.lpszClassName, L"UHURA", WS_POPUP,
        0, 0, WIN_TOAST_W, WIN_TOAST_H, NULL, NULL, hInstance, &app);
    (void)ShowWindow(app.hwnd, nCmdShow);
    (void)UpdateWindow(app.hwnd);

    bool win_running = true;
    while (win_running) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0U, 0U, PM_REMOVE) != 0) {
            if (msg.message == WM_QUIT) {
                win_running = false;
                break;
            }
            (void)TranslateMessage(&msg);
            (void)DispatchMessageW(&msg);
        }
        if (!win_running) {
            break;
        }

        on_periodic_timer(app.hwnd, &app);

        HANDLE wait_handles[2];
        DWORD handle_count = 0U;
        if (app.tick_timer_event != NULL) {
            wait_handles[handle_count++] = app.tick_timer_event;
        }
        if ((app.net_rx_event != WSA_INVALID_EVENT) && (app.net_rx_event != NULL)) {
            wait_handles[handle_count++] = app.net_rx_event;
        }

        const DWORD wr = MsgWaitForMultipleObjects(
            handle_count,
            (handle_count > 0U) ? wait_handles : NULL,
            FALSE,
            10U,
            QS_ALLINPUT
        );
        if ((app.net_rx_event != WSA_INVALID_EVENT) && (app.net_rx_event != NULL) &&
            (wr < ((DWORD)WAIT_OBJECT_0 + handle_count))) {
            (void)WSAResetEvent(app.net_rx_event);
        }
    }

    if (app.net_rx_event != WSA_INVALID_EVENT) {
        (void)WSAEventSelect(app.udp.sock.handle, NULL, 0);
        (void)WSACloseEvent(app.net_rx_event);
        app.net_rx_event = WSA_INVALID_EVENT;
    }
    if (app.tick_timer_event != NULL) {
        (void)CancelWaitableTimer(app.tick_timer_event);
        (void)CloseHandle(app.tick_timer_event);
        app.tick_timer_event = NULL;
    }

    if ((app.held_button != HELD_BTN_NONE) || app.space_ptt_held) {
        IntercomCore_set_ptt(&app.core, PTT_RELEASED);
        win_drain_tx(&app);
    }

    if (app.toast_hwnd != NULL) {
        (void)DestroyWindow(app.toast_hwnd);
        app.toast_hwnd = NULL;
    }
    if (app.font_title != NULL) {
        (void)DeleteObject(app.font_title);
    }
    if (app.font_bold != NULL) {
        (void)DeleteObject(app.font_bold);
    }
    if (app.font_body != NULL) {
        (void)DeleteObject(app.font_body);
    }
    if (app.font_mono != NULL) {
        (void)DeleteObject(app.font_mono);
    }

    WinAudioHal_stop_and_close(&app.audio);
    (void)timeEndPeriod(1U);
    WinLanDiscovery_close(&app.discovery);
    WinUdpTransport_close(&app.udp);
    SwitchboardClient_wipe(&app.sb_client);
    IntercomCore_wipe(&app.core);
    KringKeyring_wipe(&app.keyring);
    if (app.msgs != NULL) {
        SecureZeroMemory(app.msgs, sizeof(*app.msgs)); /* Received speech is private */
        (void)VirtualFree(app.msgs, 0U, MEM_RELEASE);
        app.msgs = NULL;
    }
    return 0;
}
