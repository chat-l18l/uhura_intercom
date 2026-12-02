#include "core/crypto_identity.h"
#include "core/intercom_core.h"
#include "core/lan_beacon.h"
#include "platform/linux_hal.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * Main Linux Intercom Node Runner ('UHUR' v2 Zero-Magic + Off-Grid LAN Discovery)
 * Strictly zero global variables (Rule 4): uses signalfd + timerfd + poll()
 * and a single AppRuntime_Owned in main().
 * ========================================================================= */
enum {
    KRING_NAME_MAX_LEN = 48U
};

typedef struct {
    IntercomCore_Owned      core;
    UdpTransport_Owned      udp;
    LanDiscovery_Owned      discovery;
    SwitchboardClient_Owned sb_client;
    KringKeyring_Owned      keyring;
    AudioHal_Owned          audio;
    CliControl_Owned        cli;
    FileDesc           timer_fd;
    FileDesc           signal_fd;
    NodeId             local_node_id;
    NodePublicKey      local_pubkey;
    BootSessionSalt    local_boot_salt;
    NodeCodeString     local_node_code;
    char               local_name[UHURA_STATION_NAME_MAX];
    char               primary_kring[KRING_NAME_MAX_LEN];
    char               keyfile_path[UHURA_PATH_MAX_BYTES];
    char               bind_ip[UHURA_IP_STRING_MAX];
    char               cap_dev[UHURA_DEVICE_NAME_MAX];
    char               play_dev[UHURA_DEVICE_NAME_MAX];
    UdpPort            bind_port;
    MonotonicTimeUs    last_beacon_tx;
    PttButtonState     ptt_state;
    CallKind           ptt_call_kind;
    uint32_t           synth_phase_q32;
    uint32_t           synth_tick_counter;
} AppRuntime_Owned;

/* Sine lookup for headless --no-audio test tone (440 Hz A4) */
static const int16_t TEST_SINE_32[32] = {
       0,   978,  1919,  2786,  3546,  4170,  4634,  4919,
    5016,  4919,  4634,  4170,  3546,  2786,  1919,   978,
       0,  -978, -1919, -2786, -3546, -4170, -4634, -4919,
   -5016, -4919, -4634, -4170, -3546, -2786, -1919,  -978
};

static MonotonicTimeUs monotonic_now_us(void) {
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t sec_us  = (uint64_t)ts.tv_sec * 1000000ULL;
    const uint64_t nsec_us = (uint64_t)ts.tv_nsec / 1000ULL;
    return (MonotonicTimeUs){ .us = sec_us + nsec_us };
}

static void copy_cstr_bounded(char *dst, size_t cap, const char *src) {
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

static bool parse_u16_strict(const char *s, uint16_t *out_val) {
    if ((s == NULL) || (s[0] == '\0') || (out_val == NULL)) {
        return false;
    }
    char *endp = NULL;
    const unsigned long val = strtoul(s, &endp, 10);
    if ((endp == s) || (*endp != '\0') || (val > 65535UL)) {
        return false;
    }
    *out_val = (uint16_t)val;
    return true;
}

/* Parses comma/semicolon separated list of NodeCodes ("XXXX-XXXX-XXXX-XXXX") or slot IDs */
static bool apply_allow_listen_arg(AppRuntime_Owned *app, const char *list_str) {
    assert(app != NULL);
    if (list_str == NULL) {
        return false;
    }

    const char *p = list_str;
    bool any_ok   = false;
    for (size_t guard = 0U; (guard < (size_t)UHURA_MAX_PEERS) && (*p != '\0'); ++guard) {
        while ((*p != '\0') && (isspace((unsigned char)*p) || (*p == ',') || (*p == ';'))) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }

        const char *tok_start = p;
        while ((*p != '\0') && (*p != ',') && (*p != ';')) {
            ++p;
        }
        size_t tok_len = (size_t)(p - tok_start);
        while ((tok_len > 0U) && isspace((unsigned char)tok_start[tok_len - 1U])) {
            --tok_len;
        }
        if (tok_len == 0U) {
            continue;
        }

        /* 1. Try 64-bit cryptographic NodeCode ("XXXX-XXXX-XXXX-XXXX") */
        NodeId parsed_node = {0};
        if (CryptoIdentity_parse_node_code(
                (ByteSlice_Loaned){ .data = (const uint8_t *)tok_start, .len = tok_len },
                &parsed_node
            ) == CRYPTO_OK) {
            if (IntercomCore_set_node_listen_permission(&app->core, (NodeListenPermissionParams){
                    .peer_node_id = parsed_node,
                    .permission   = LISTEN_PERM_ALLOWED
                }) == CORE_OK) {
                any_ok = true;
                continue;
            }
        }

        /* 2. Fallback: numeric slot ID 1..16 */
        char num_buf[16];
        if (tok_len < sizeof(num_buf)) {
            memcpy(num_buf, tok_start, tok_len);
            num_buf[tok_len] = '\0';
            uint16_t slot_u16 = 0U;
            if (parse_u16_strict(num_buf, &slot_u16) &&
                (slot_u16 >= 1U) &&
                (slot_u16 <= (uint16_t)UHURA_MAX_PEERS)) {
                if (IntercomCore_set_peer_listen_permission(&app->core, (PeerPermissionParams){
                        .station    = { .id = (uint8_t)slot_u16 },
                        .permission = LISTEN_PERM_ALLOWED
                    }) == CORE_OK) {
                    any_ok = true;
                    continue;
                }
            }
        }

        return false;
    }

    return any_ok;
}

static void print_usage(const char *prog) {
    (void)fprintf(
        stderr,
        "Gebruik (Off-Grid LAN Discovery + Optioneel WAN Switchboard + 'UHUR' v2):\n"
        "  %s [--name <Naam>] [--kring <KringNaam>] [--server <HostOfIP[:Poort],...>]\n"
        "     [--allow-listen <NodeCode,...>] [--port <AudioPoort>] [--keyfile <Pad>]\n"
        "     [--volume <0..100>] [--capture-dev <ALSA>] [--playback-dev <ALSA>]\n"
        "     [--no-chime] [--no-audio]\n\n"
        "Voorbeeld 1 (100%% Off-Grid op hetzelfde Wi-Fi / LAN — geen IP's of server nodig):\n"
        "  %s --name Linux-Zolder --kring thuis\n\n"
        "Voorbeeld 2 (Overal over Internet via Amsterdam Dual-VPS Switchboard):\n"
        "  %s --name Linux-Zolder --kring gezin-oetelaar \\\n"
        "     --server uhura1.hexnut.net:4711,uhura2.hexnut.net:4711\n",
        prog,
        prog,
        prog
    );
}

NODISCARD static FileDesc create_frame_timerfd(void) {
    const int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (tfd < 0) {
        return (FileDesc){ .fd = -1 };
    }

    const long frame_ns = (long)UHURA_FRAME_DURATION_MS * 1000000L;
    struct itimerspec its = {
        .it_interval = { .tv_sec = 0, .tv_nsec = frame_ns },
        .it_value    = { .tv_sec = 0, .tv_nsec = frame_ns }
    };
    if (timerfd_settime(tfd, 0, &its, NULL) < 0) {
        (void)close(tfd);
        return (FileDesc){ .fd = -1 };
    }
    return (FileDesc){ .fd = tfd };
}

NODISCARD static FileDesc create_stop_signalfd(void) {
    sigset_t mask;
    (void)sigemptyset(&mask);
    (void)sigaddset(&mask, SIGINT);
    (void)sigaddset(&mask, SIGTERM);

    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        return (FileDesc){ .fd = -1 };
    }

    const int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    return (FileDesc){ .fd = sfd };
}

static LanDiscoveryBeaconParams make_beacon_params(const AppRuntime_Owned *app) {
    return (LanDiscoveryBeaconParams){
        .keyring          = &app->keyring,
        .local_node_id    = app->local_node_id,
        .local_pubkey     = app->local_pubkey,
        .local_boot_salt  = app->local_boot_salt,
        .local_audio_port = app->bind_port,
        .station_name     = app->local_name
    };
}

static SbClientNoncePair draw_sb_nonce_pair(void) {
    SbClientNoncePair pair = {0};
    (void)LinuxCryptoHal_random_nonce24(&pair.card_nonce);
    (void)LinuxCryptoHal_random_nonce24(&pair.outer_nonce);
    return pair;
}

static bool is_local_nic_ipv4(const LanDiscovery_Owned *disc, Ipv4BigEndian ip) {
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

static bool add_server_list_str(AppRuntime_Owned *app, const char *list_str) {
    const char *p = list_str;
    for (size_t guard = 0U; (guard < 4U) && (p != NULL) && (*p != '\0'); ++guard) {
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
        if ((tlen == 0U) || (tlen >= 120U)) {
            continue;
        }
        char spec[128];
        memcpy(spec, tok, tlen);
        spec[tlen] = '\0';

        SbUdpEndpoint resolved = {0};
        if (UdpTransport_resolve_server_spec(spec, &resolved) != HAL_OK) {
            (void)fprintf(stderr, "Fout: kon --server '%s' niet resolven.\n", spec);
            return false;
        }

        const bool same_local_port =
            (resolved.port.port == app->bind_port.port) &&
            is_local_nic_ipv4(&app->discovery, resolved.ip);
        const SbClientError add_err = SwitchboardClient_add_server(&app->sb_client, resolved);
        if (same_local_port || (add_err == SB_CLI_ERR_SELF_ENDPOINT)) {
            const unsigned int suggested_port =
                (app->bind_port.port < 65535U) ? ((unsigned int)app->bind_port.port + 1U) : 4712U;
            (void)fprintf(
                stderr,
                "Fout: --server '%s' wijst naar dezelfde UDP-poort (%u) op deze eigen machine (self-loop!).\n"
                "Tip : start deze client op een andere lokale poort, bijv.: --port %u\n",
                spec,
                (unsigned int)app->bind_port.port,
                suggested_port
            );
            return false;
        }
        if (add_err != SB_CLI_OK) {
            return false;
        }
    }
    return true;
}

static void drain_tx_outbox(AppRuntime_Owned *app, MonotonicTimeUs now) {
    SbClientTxDatagram_Owned ctrl_tx = {0};
    for (size_t cg = 0U; cg < (size_t)UHURA_SB_CLIENT_OUTBOX_CAP; ++cg) {
        if (SwitchboardClient_pop_ctrl_tx_move(&app->sb_client, &ctrl_tx) != SB_CLI_OK) {
            break;
        }
        (void)UdpTransport_send_to_endpoint(
            &app->udp,
            ctrl_tx.destination,
            SbWirePacket_loan(&ctrl_tx.packet)
        );
    }

    TxEnvelope_Owned env = {0};
    for (size_t guard = 0U; guard < (size_t)UHURA_TX_OUTBOX_CAPACITY; ++guard) {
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
                (void)UdpTransport_send_to_endpoint(
                    &app->udp,
                    routed.destination,
                    SbWirePacket_loan(&routed.wire_packet)
                );
            } else {
                (void)UdpTransport_send_fanout(&app->udp, (UdpFanoutSendParams){
                    .recipients = TargetPeerMask_from_station(slot),
                    .datagram   = WireDatagram_loan(&env.datagram)
                });
            }
        }
    }
}

static void fill_synth_mic_frame(AppRuntime_Owned *app, PcmFrame_Owned *out_mic) {
    PcmFrame_init_silence(out_mic);
    app->synth_tick_counter += 1U;

    const DuplexState st = DuplexGate_state(&app->core.duplex_gate);
    if (st == DUPLEX_STATE_TRANSMITTING) {
        const uint32_t step_440_q32 = 39370534U;
        for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
            const size_t idx    = (size_t)((app->synth_phase_q32 >> 27U) & 0x1FU);
            out_mic->samples[i] = TEST_SINE_32[idx];
            app->synth_phase_q32 += step_440_q32;
        }
    } else if (st == DUPLEX_STATE_AUTO_REPLY_TX) {
        if ((app->synth_tick_counter % (uint32_t)UHURA_FRAMES_PER_SECOND) < 4U) {
            const uint32_t step_220_q32 = 19685267U;
            for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
                const size_t idx    = (size_t)((app->synth_phase_q32 >> 27U) & 0x1FU);
                out_mic->samples[i] = (int16_t)(TEST_SINE_32[idx] >> 3);
                app->synth_phase_q32 += step_220_q32;
            }
        }
    }
}

static void adjust_user_volume(AppRuntime_Owned *app, int delta_pct) {
    const int cur = (int)AudioDsp_user_volume(&app->core.audio_dsp).pct;
    int next = cur + delta_pct;
    if (next < 0) {
        next = 0;
    } else if (next > 100) {
        next = 100;
    }
    IntercomCore_set_user_volume(&app->core, (VolumePercent){ .pct = (uint8_t)next });
}

int main(int argc, char **argv) {
    AppRuntime_Owned app;
    memset(&app, 0, sizeof(app));
    app.timer_fd.fd  = -1;
    app.signal_fd.fd = -1;
    app.bind_port    = (UdpPort){ .port = 4711U };
    copy_cstr_bounded(app.local_name, sizeof(app.local_name), "Linux-Post");
    copy_cstr_bounded(app.primary_kring, sizeof(app.primary_kring), "thuis");
    copy_cstr_bounded(app.keyfile_path, sizeof(app.keyfile_path), "uhura_node.key");
    copy_cstr_bounded(app.bind_ip, sizeof(app.bind_ip), "0.0.0.0");
    copy_cstr_bounded(app.cap_dev, sizeof(app.cap_dev), "default");
    copy_cstr_bounded(app.play_dev, sizeof(app.play_dev), "default");
    KringKeyring_init(&app.keyring);

    StationId local_id        = { .id = 1U };
    VolumePercent init_volume = { .pct = 80U };
    ChimeMode chime_mode      = CHIME_ENABLED;
    AudioBackendMode aud_mode = AUDIO_MODE_ALSA;
    bool any_kring_added      = false;

    for (int i = 1; i < argc; ++i) {
        if ((strcmp(argv[i], "--help") == 0) || (strcmp(argv[i], "-h") == 0)) {
            print_usage(argv[0]);
            return 0;
        } else if ((strcmp(argv[i], "--id") == 0) && ((i + 1) < argc)) {
            uint16_t v = 0U;
            if (!parse_u16_strict(argv[++i], &v) || (v < 1U) || (v > (uint16_t)UHURA_MAX_PEERS)) {
                (void)fprintf(stderr, "Ongeldig --id (1..16)\n");
                return 1;
            }
            local_id.id = (uint8_t)v;
        } else if ((strcmp(argv[i], "--name") == 0) && ((i + 1) < argc)) {
            copy_cstr_bounded(app.local_name, sizeof(app.local_name), argv[++i]);
        } else if ((strcmp(argv[i], "--kring") == 0) && ((i + 1) < argc)) {
            const char *kr = argv[++i];
            if (!any_kring_added) {
                copy_cstr_bounded(app.primary_kring, sizeof(app.primary_kring), kr);
            }
            if (KringKeyring_add_kring(
                    &app.keyring,
                    (ByteSlice_Loaned){ .data = (const uint8_t *)kr, .len = strlen(kr) }
                ) == CRYPTO_OK) {
                any_kring_added = true;
            }
        } else if ((strcmp(argv[i], "--keyfile") == 0) && ((i + 1) < argc)) {
            copy_cstr_bounded(app.keyfile_path, sizeof(app.keyfile_path), argv[++i]);
        } else if ((strcmp(argv[i], "--bind") == 0) && ((i + 1) < argc)) {
            copy_cstr_bounded(app.bind_ip, sizeof(app.bind_ip), argv[++i]);
        } else if ((strcmp(argv[i], "--port") == 0) && ((i + 1) < argc)) {
            if (!parse_u16_strict(argv[++i], &app.bind_port.port) || (app.bind_port.port == 0U)) {
                (void)fprintf(stderr, "Ongeldige --port\n");
                return 1;
            }
        } else if ((strcmp(argv[i], "--volume") == 0) && ((i + 1) < argc)) {
            uint16_t vol_u16 = 0U;
            if (!parse_u16_strict(argv[++i], &vol_u16) || (vol_u16 > 100U)) {
                (void)fprintf(stderr, "Ongeldig --volume (0..100)\n");
                return 1;
            }
            init_volume.pct = (uint8_t)vol_u16;
        } else if ((strcmp(argv[i], "--capture-dev") == 0) && ((i + 1) < argc)) {
            copy_cstr_bounded(app.cap_dev, sizeof(app.cap_dev), argv[++i]);
        } else if ((strcmp(argv[i], "--playback-dev") == 0) && ((i + 1) < argc)) {
            copy_cstr_bounded(app.play_dev, sizeof(app.play_dev), argv[++i]);
        } else if (strcmp(argv[i], "--no-chime") == 0) {
            chime_mode = CHIME_DISABLED;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            aud_mode = AUDIO_MODE_SYNTH_NO_HW;
        } else if (((strcmp(argv[i], "--allow-listen") == 0) ||
                    (strcmp(argv[i], "--server") == 0)) && ((i + 1) < argc)) {
            ++i; /* Applied after IntercomCore / SwitchboardClient init */
        } else {
            (void)fprintf(stderr, "Onbekende optie: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (!any_kring_added) {
        (void)KringKeyring_add_kring(
            &app.keyring,
            (ByteSlice_Loaned){ .data = (const uint8_t *)"thuis", .len = 5U }
        );
    }

    NodeKeypair_Owned loaded_kp = {0};
    if ((LinuxCryptoHal_load_or_create_identity(app.keyfile_path, &loaded_kp) != HAL_OK) ||
        (LinuxCryptoHal_random_boot_salt(&app.local_boot_salt) != HAL_OK)) {
        (void)fprintf(stderr, "Fout: kon node-sleutel ('%s') of CSPRNG niet laden.\n", app.keyfile_path);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    app.local_node_id   = loaded_kp.node_id;
    app.local_pubkey    = loaded_kp.public_key;
    app.local_node_code = CryptoIdentity_format_node_code(app.local_node_id);

    /* Bind unicast UDP socket FIRST so port conflicts (e.g. switchboard on 4711) fail immediately */
    if (UdpTransport_open(&app.udp, (UdpBindParams){
            .bind_ip   = app.bind_ip,
            .bind_port = app.bind_port
        }) != HAL_OK) {
        const unsigned int suggested_port =
            (app.bind_port.port < 65535U) ? ((unsigned int)app.bind_port.port + 1U) : 4712U;
        (void)fprintf(
            stderr,
            "Fout: UDP-poort %u is al in gebruik op deze machine (draait uhura of uhura-switchboard al?).\n"
            "Tip : kies een vrije lokale poort met bijv. --port %u\n",
            (unsigned int)app.bind_port.port,
            suggested_port
        );
        NodeKeypair_wipe(&loaded_kp);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    if (LanDiscovery_open(&app.discovery) != HAL_OK) {
        (void)fprintf(stderr, "Waarschuwing: kon LAN Discovery poort %u niet openen.\n",
                      (unsigned int)UHURA_LAN_DISCOVERY_PORT);
    }

    Ipv4BigEndian hint_ip = { .addr_be = 0U };
    if (app.discovery.is_open && (app.discovery.iface_count > 0U)) {
        hint_ip.addr_be = ntohl(app.discovery.ifaces[0].iface_addr.s_addr);
    }

    SwitchboardClient_init(&app.sb_client, (SbClientInitParams){
        .local_node_id   = app.local_node_id,
        .local_pubkey    = app.local_pubkey,
        .local_boot_salt = app.local_boot_salt,
        .local_lan_hint  = { .ip = hint_ip, .port = app.bind_port },
        .station_name    = app.local_name
    });
    for (int i = 1; i < argc; ++i) {
        if ((strcmp(argv[i], "--kring") == 0) && ((i + 1) < argc)) {
            const char *kr = argv[++i];
            (void)SwitchboardClient_add_kring(
                &app.sb_client,
                (ByteSlice_Loaned){ .data = (const uint8_t *)kr, .len = strlen(kr) }
            );
        }
    }
    if (!any_kring_added) {
        (void)SwitchboardClient_add_kring(
            &app.sb_client,
            (ByteSlice_Loaned){ .data = (const uint8_t *)"thuis", .len = 5U }
        );
    }
    for (int i = 1; i < argc; ++i) {
        if ((strcmp(argv[i], "--server") == 0) && ((i + 1) < argc)) {
            const char *srv_spec = argv[++i];
            if (!add_server_list_str(&app, srv_spec)) {
                LanDiscovery_close(&app.discovery);
                UdpTransport_close(&app.udp);
                NodeKeypair_wipe(&loaded_kp);
                SwitchboardClient_wipe(&app.sb_client);
                KringKeyring_wipe(&app.keyring);
                return 1;
            }
        }
    }

    if (IntercomCore_init(&app.core, (IntercomConfigParams){
            .local_station   = local_id,
            .opus_bitrate    = { .bps = (uint32_t)UHURA_DEFAULT_BITRATE_BPS },
            .fec_mode        = FEC_ENABLED,
            .jitter_prefetch = { .count = (uint16_t)UHURA_DEFAULT_PREFETCH_SLOTS },
            .hangover_frames = { .count = (uint16_t)UHURA_DEFAULT_HANGOVER_FRAMES },
            .chime_mode      = chime_mode
        }) != CORE_OK) {
        LanDiscovery_close(&app.discovery);
        UdpTransport_close(&app.udp);
        NodeKeypair_wipe(&loaded_kp);
        SwitchboardClient_wipe(&app.sb_client);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    if (IntercomCore_enable_crypto(&app.core, &loaded_kp, app.local_boot_salt) != CORE_OK) {
        LanDiscovery_close(&app.discovery);
        UdpTransport_close(&app.udp);
        NodeKeypair_wipe(&loaded_kp);
        SwitchboardClient_wipe(&app.sb_client);
        IntercomCore_wipe(&app.core);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }
    IntercomCore_set_user_volume(&app.core, init_volume);

    /* Apply --allow-listen NodeCodes */
    for (int i = 1; i < argc; ++i) {
        if ((strcmp(argv[i], "--allow-listen") == 0) && ((i + 1) < argc)) {
            if (!apply_allow_listen_arg(&app, argv[++i])) {
                (void)fprintf(stderr, "Fout: ongeldige --allow-listen NodeCode.\n");
                LanDiscovery_close(&app.discovery);
                UdpTransport_close(&app.udp);
                SwitchboardClient_wipe(&app.sb_client);
                IntercomCore_wipe(&app.core);
                KringKeyring_wipe(&app.keyring);
                return 1;
            }
        }
    }

    (void)fprintf(
        stdout,
        "========================================================================\n"
        " UHURA v2 Intercom — '%s'\n"
        " Mijn NodeCode : %s   (zet deze bij allow_listen op Ma's kastje)\n"
        " Actieve Kring : %s   (Audio UDP: %u, Discovery UDP: %u)\n"
        " Netwerkmodus  : %s\n"
        "========================================================================\n",
        app.local_name,
        app.local_node_code.chars,
        app.primary_kring,
        (unsigned int)app.bind_port.port,
        (unsigned int)UHURA_LAN_DISCOVERY_PORT,
        SwitchboardClient_has_servers(&app.sb_client)
            ? "LAN + WAN Switchboard actief"
            : "100% Off-Grid LAN (geen --server)"
    );
    (void)fflush(stdout);

    if (AudioHal_open_and_start(&app.audio, (AudioHalConfigParams){
            .capture_device  = app.cap_dev,
            .playback_device = app.play_dev,
            .alsa_latency    = { .ms = 80U },
            .mode            = aud_mode
        }) != HAL_OK) {
        (void)fprintf(
            stderr,
            "Fout: kon ALSA ('%s' / '%s') niet openen (tip: gebruik --no-audio om zonder mic/speaker te testen).\n",
            app.cap_dev,
            app.play_dev
        );
        LanDiscovery_close(&app.discovery);
        UdpTransport_close(&app.udp);
        SwitchboardClient_wipe(&app.sb_client);
        IntercomCore_wipe(&app.core);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    (void)CliControl_open(&app.cli);
    app.timer_fd  = create_frame_timerfd();
    app.signal_fd = create_stop_signalfd();

    if ((app.timer_fd.fd < 0) || (app.signal_fd.fd < 0)) {
        CliControl_close(&app.cli);
        AudioHal_stop_and_close(&app.audio);
        LanDiscovery_close(&app.discovery);
        UdpTransport_close(&app.udp);
        SwitchboardClient_wipe(&app.sb_client);
        IntercomCore_wipe(&app.core);
        KringKeyring_wipe(&app.keyring);
        return 1;
    }

    /* Fire immediate LAN Discovery beacon + Switchboard registration at t=0 */
    app.last_beacon_tx = monotonic_now_us();
    LanDiscovery_broadcast_beacons(&app.discovery, make_beacon_params(&app));
    if (SwitchboardClient_has_servers(&app.sb_client)) {
        SwitchboardClient_tick(&app.sb_client, (SbClientTickParams){
            .nonces = draw_sb_nonce_pair(),
            .now    = app.last_beacon_tx
        });
        drain_tx_outbox(&app, app.last_beacon_tx);
    }

    uint32_t ui_tick_div = 0U;
    uint32_t sb_tick_div = 0U;
    bool running         = true;

    while (running) {
        struct pollfd pfds[5];
        pfds[0] = (struct pollfd){ .fd = UdpTransport_poll_fd(&app.udp).fd,       .events = POLLIN };
        pfds[1] = (struct pollfd){ .fd = app.timer_fd.fd,                         .events = POLLIN };
        pfds[2] = (struct pollfd){ .fd = app.signal_fd.fd,                        .events = POLLIN };
        pfds[3] = (struct pollfd){ .fd = CliControl_poll_fd(&app.cli).fd,         .events = POLLIN };
        pfds[4] = (struct pollfd){ .fd = LanDiscovery_poll_fd(&app.discovery).fd, .events = POLLIN };

        const int ready = poll(pfds, 5U, 100);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        const MonotonicTimeUs now = monotonic_now_us();

        /* 1. Stop signal */
        if ((pfds[2].revents & POLLIN) != 0) {
            struct signalfd_siginfo fdsi;
            (void)read(app.signal_fd.fd, &fdsi, sizeof(fdsi));
            running = false;
            break;
        }

        /* 2. Incoming Off-Grid LAN Discovery beacons (port 4710) */
        if ((pfds[4].fd >= 0) && ((pfds[4].revents & POLLIN) != 0)) {
            LanDiscovery_poll_rx(
                &app.discovery,
                make_beacon_params(&app),
                &app.core,
                &app.udp,
                &app.sb_client,
                now
            );
            ui_tick_div = 10U;
        }

        /* 3. Incoming Switchboard replies OR 'UHUR' v2 encrypted audio/control datagrams */
        if ((pfds[0].revents & POLLIN) != 0) {
            for (size_t rx_i = 0U; rx_i < 32U; ++rx_i) {
                SbWirePacket_Owned rx_pkt = {0};
                SbUdpEndpoint rx_src      = {0};
                StationId hinted_slot     = { .id = 0U };
                const HalError rx_err = UdpTransport_recv_any(&app.udp, &rx_pkt, &rx_src, &hinted_slot);
                if (rx_err == HAL_ERR_WOULD_BLOCK) {
                    break;
                }
                if ((rx_err != HAL_OK) || !rx_pkt.is_valid) {
                    continue;
                }

                if (SwitchboardClient_has_servers(&app.sb_client)) {
                    const bool consumed = SwitchboardClient_try_consume_control_rx(
                        &app.sb_client,
                        &app.core,
                        (SbClientRxParams){
                            .source_endpoint = rx_src,
                            .raw_datagram    = SbWirePacket_loan(&rx_pkt),
                            .reply_nonces    = draw_sb_nonce_pair(),
                            .now             = now
                        }
                    );
                    if (consumed) {
                        ui_tick_div = 10U;
                        continue;
                    }
                }

                IntercomCore_on_rx_datagram(&app.core, (IntercomRxDatagramParams){
                    .raw_datagram  = SbWirePacket_loan(&rx_pkt),
                    .now           = now,
                    .hinted_sender = hinted_slot
                });

                if (StationId_is_valid(app.core.last_rx_verified_sender)) {
                    SwitchboardClient_note_verified_v2_rx(&app.sb_client, (SbClientVerifiedRxParams){
                        .slot            = app.core.last_rx_verified_sender,
                        .source_endpoint = rx_src,
                        .now             = now
                    });
                }
            }
            drain_tx_outbox(&app, now);
        }

        /* 4. Interactive CLI commands */
        if ((pfds[3].fd >= 0) && ((pfds[3].revents & POLLIN) != 0)) {
            const CliCommand cmd = CliControl_read_command(&app.cli);
            if (cmd.kind == CLI_CMD_QUIT) {
                running = false;
                break;
            } else if (cmd.kind == CLI_CMD_TOGGLE_PTT) {
                app.ptt_state     = (app.ptt_state == PTT_PRESSED) ? PTT_RELEASED : PTT_PRESSED;
                app.ptt_call_kind = CALL_KIND_NORMAL_PTT;
                IntercomCore_set_ptt_command(&app.core, (PttCommandParams){
                    .button    = app.ptt_state,
                    .call_kind = CALL_KIND_NORMAL_PTT
                });
                drain_tx_outbox(&app, now);
            } else if (cmd.kind == CLI_CMD_TOGGLE_CARE_PTT) {
                if (app.ptt_state == PTT_PRESSED) {
                    app.ptt_state = PTT_RELEASED;
                } else {
                    app.ptt_state     = PTT_PRESSED;
                    app.ptt_call_kind = CALL_KIND_CARE_LISTEN;
                }
                IntercomCore_set_ptt_command(&app.core, (PttCommandParams){
                    .button    = app.ptt_state,
                    .call_kind = app.ptt_call_kind
                });
                drain_tx_outbox(&app, now);
            } else if (cmd.kind == CLI_CMD_RELEASE_PTT) {
                app.ptt_state = PTT_RELEASED;
                IntercomCore_set_ptt_command(&app.core, (PttCommandParams){
                    .button    = PTT_RELEASED,
                    .call_kind = app.ptt_call_kind
                });
                drain_tx_outbox(&app, now);
            } else if (cmd.kind == CLI_CMD_ABORT_LISTEN) {
                IntercomCore_abort_care_listen(&app.core);
                drain_tx_outbox(&app, now);
            } else if (cmd.kind == CLI_CMD_VOL_DOWN) {
                adjust_user_volume(&app, -10);
            } else if (cmd.kind == CLI_CMD_VOL_UP) {
                adjust_user_volume(&app, +10);
            } else if (cmd.kind == CLI_CMD_TOGGLE_STATION) {
                const TargetPeerMask cur = IntercomCore_selected_targets(&app.core);
                const TargetPeerMask next = TargetPeerMask_contains(cur, cmd.station_arg)
                    ? TargetPeerMask_without_station(cur, cmd.station_arg)
                    : TargetPeerMask_with_station(cur, cmd.station_arg);
                IntercomCore_set_targets(&app.core, next);
            } else if (cmd.kind == CLI_CMD_SELECT_ALL) {
                IntercomCore_set_targets(&app.core, TargetPeerMask_all());
            } else if (cmd.kind == CLI_CMD_CLEAR_TARGETS) {
                IntercomCore_set_targets(&app.core, TargetPeerMask_none());
            }
            ui_tick_div = 10U;
        }

        /* 5. 10 ms deterministic audio & protocol tick + 5s LAN Discovery Beacon */
        if ((pfds[1].revents & POLLIN) != 0) {
            uint64_t expirations = 0ULL;
            (void)read(app.timer_fd.fd, &expirations, sizeof(expirations));
            if (expirations > 4ULL) {
                expirations = 4ULL;
            }

            for (uint64_t t = 0ULL; t < expirations; ++t) {
                PcmFrame_Owned mic_frame = {0};
                if (aud_mode == AUDIO_MODE_SYNTH_NO_HW) {
                    fill_synth_mic_frame(&app, &mic_frame);
                } else {
                    if (SpscPcmRing_pop_move(&app.audio.capture_ring, &mic_frame) != RING_OK) {
                        PcmFrame_init_silence(&mic_frame);
                    }
                }

                PcmFrame_Owned spk_frame = {0};
                IntercomCore_tick_frame(
                    &app.core,
                    (IntercomTickParams){
                        .mic_pcm = PcmFrame_loan(&mic_frame),
                        .now     = now
                    },
                    &spk_frame
                );

                if (aud_mode == AUDIO_MODE_ALSA) {
                    (void)SpscPcmRing_push_move(&app.audio.playback_ring, &spk_frame);
                }

                drain_tx_outbox(&app, now);
            }

            if ((now.us >= app.last_beacon_tx.us) &&
                ((now.us - app.last_beacon_tx.us) >= (uint64_t)UHURA_LAN_BEACON_INTERVAL_US)) {
                app.last_beacon_tx = now;
                LanDiscovery_broadcast_beacons(&app.discovery, make_beacon_params(&app));
            }

            sb_tick_div += 1U;
            if ((sb_tick_div >= 25U) && SwitchboardClient_has_servers(&app.sb_client)) {
                sb_tick_div = 0U;
                SwitchboardClient_tick(&app.sb_client, (SbClientTickParams){
                    .nonces = draw_sb_nonce_pair(),
                    .now    = now
                });
                drain_tx_outbox(&app, now);
            }

            ui_tick_div += 1U;
            if (ui_tick_div >= 5U) {
                ui_tick_div = 0U;
                CliControl_render_status(&app.cli, (CliStatusRenderParams){
                    .core            = &app.core,
                    .sb_client       = &app.sb_client,
                    .local_name      = app.local_name,
                    .local_node_code = app.local_node_code.chars,
                    .primary_kring   = app.primary_kring,
                    .now             = now
                });
            }
        }
    }

    if (app.ptt_state == PTT_PRESSED) {
        IntercomCore_set_ptt_command(&app.core, (PttCommandParams){
            .button    = PTT_RELEASED,
            .call_kind = app.ptt_call_kind
        });
        drain_tx_outbox(&app, monotonic_now_us());
    }

    if (app.timer_fd.fd >= 0) {
        (void)close(app.timer_fd.fd);
    }
    if (app.signal_fd.fd >= 0) {
        (void)close(app.signal_fd.fd);
    }
    CliControl_close(&app.cli);
    AudioHal_stop_and_close(&app.audio);
    LanDiscovery_close(&app.discovery);
    UdpTransport_close(&app.udp);
    SwitchboardClient_wipe(&app.sb_client);
    IntercomCore_wipe(&app.core);
    KringKeyring_wipe(&app.keyring);
    return 0;
}
