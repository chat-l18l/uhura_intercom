#ifndef UHURA_PLATFORM_ESP32_BRINGUP_H
#define UHURA_PLATFORM_ESP32_BRINGUP_H

#include "core/audio_dsp.h"
#include "core/discovery_engine.h"
#include "core/intercom_core.h"
#include "core/loopback_recorder.h"
#include "core/message_inbox.h"
#include "core/message_player.h"
#include "core/panel_gesture.h"
#include "core/opus_codec.h"
#include "core/spsc_pcm_ring.h"
#include "core/switchboard_client.h"
#include "platform/esp32/amp_tas5805m.h"
#include "platform/esp32/audio_i2s_esp32.h"
#include "platform/esp32/board_profile.h"
#include "core/panel_input.h"
#include "core/talk_arbiter.h"
#include "platform/esp32/console_uart_esp32.h"
#include "platform/esp32/expander_mcp23017_esp32.h"
#include "platform/esp32/i2c_bus_esp32.h"
#include "platform/esp32/identity_nvs_esp32.h"
#include "platform/esp32/led_strip_esp32.h"
#include "platform/esp32/net_udp_esp32.h"
#include "platform/esp32/net_wifi_esp32.h"
#include "platform/esp32/power_sense_esp32.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* =========================================================================
 * Shared Bring-Up Arenas & Stage Entry Points (Step B1 .. B4)
 *
 * Critical System Invariant #3 (AGENTS.md): every arena below except
 * EspPsramAppArena_Owned lives in internal SRAM (.dram0.bss); the large
 * IntercomCore arena lives in mapped PSRAM (EXT_RAM_BSS_ATTR).
 * ========================================================================= */

enum {
    BRINGUP_CORE_TASK_STACK_BYTES = 32768U, /* 32 KB internal SRAM stack (0 heap malloc!) */
    BRINGUP_POLL_PERIOD_MS        = 20U,
    BRINGUP_STATUS_TICKS          = 250U    /* 250 * 20 ms = every 5.0 seconds */
};

typedef struct {
    SpscPcmRing_Owned capture_ring;
    SpscPcmRing_Owned playback_ring;
    PcmFrame_Owned    synth_tx_frame;
    PcmFrame_Owned    speaker_out_frame;
} EspSramAudioArena_Owned;

typedef struct {
    IntercomCore_Owned      primary_core;
    IntercomCore_Owned      loopback_peer_core; /* Used in Step B1 on-chip loopback proof */
    SwitchboardClient_Owned sb_client;
} EspPsramAppArena_Owned;

/* Step B4b live intercom state (bring-up task only) */
typedef struct {
    NetUdp_Owned       net;
    KringKeyring_Owned keyring;        /* Secret: wiped on stop */
    BootSessionSalt    boot_salt;
    PttButtonState     ptt;
    int64_t            last_beacon_us;
    uint32_t           frames;
    uint32_t           capture_stalls;  /* No mic block within 100 ms */
    uint32_t           playback_full;   /* Speaker ring full: frame dropped */
    uint64_t           cpu_sum_us;      /* rx + tick + tx per frame */
    uint64_t           cpu_max_us;
    uint32_t           window_frames;
    uint16_t           known_peers;     /* Bit per StationId already announced */
    bool               all_call;        /* PTT targets every peer known AT PRESS time */
    uint32_t           window_rx_base;  /* audio_rx at the start of the 5 s window */
    int16_t            window_spk_peak_db; /* Loudest speaker frame in the window (dBFS) */
    uint16_t           window_heard;    /* OR of IntercomCore_audible_talkers in the window */
    /* Step B4c: Care-Listen visibility & far-field sensitivity measurements */
    DuplexState        last_duplex;
    int64_t            care_opened_us;
    StationId          care_listener;
    int16_t            window_mic_peak_db;    /* Mic after board pre-gain, BEFORE AGC */
    int16_t            window_mic_rms_min_db; /* Quietest frame = noise floor estimate */
    int16_t            window_mic_rms_max_db;
    uint16_t           window_agc_max_q8;     /* 256 = x1.0 (0 dB), 4096 = x16 (+24 dB) */
    int64_t            wifi_test_started_us;  /* [R] reconnect test, 0 = idle */
    TalkArbiter_Owned  talk;                  /* B5c: who talks to whom (SW4 + panel) */
    TargetPeerMask     sw4_targets;           /* SW4 targets chosen with [1]-[9] (all_call off) */
    /* Messages phase 1 */
    PanelGesture_Owned msg_gesture;           /* Messages button: short = play, 2 s = all seen */
    NodeId             talk_nodes[UHURA_MAX_PEERS]; /* Whom our current talk goes to */
    uint8_t            talk_node_count;
    bool               talk_everyone;
    NodeId             playing_node;          /* Sender of the message being played */
    bool               messages_ready;
    bool               active;
} B4Intercom_Owned;

/* Step B5b button panel + status LEDs (bring-up task only) */
typedef struct {
    Mcp23017_Owned   mcp;
    PanelInput_Owned input;
    LedStrip_Owned   strip;
    LedFrame_Owned   frame;          /* Last frame written to the chain */
    CurrentUa        budget;         /* Chain budget for the current supply (refreshed 1x/s) */
    uint64_t         i2c_sum_us;     /* Button reads in the 5 s status window */
    uint32_t         i2c_max_us;
    uint32_t         i2c_reads;
    uint32_t         ticks;          /* Loop iterations, for the 1 s supervision */
    uint32_t         lost_events;    /* Times every held button was force-released */
    bool             frame_valid;    /* frame is what the LEDs show now */
    bool             led_error_reported;
    bool             mic_led_error_reported;
    bool             panel_ok;       /* Expander configured and readable */
    bool             strip_ok;
    bool             live_test;      /* [e]: print button events, LEDs follow buttons */
    bool             is_initialized;
} B5Panel_Owned;

typedef struct {
    BoardSafeBoot_Owned safe_boot;
    PowerSense_Owned    power_sense;
    I2cBus_Owned        i2c_bus;     /* Step B2+: single owner of the shared I2C bus */
    Tas5805mAmp_Owned   amp;         /* Step B2+: TAS5805M (Louder-ESP32) */
    AudioI2s_Owned      audio_i2s;   /* Step B2+: I2S0 duplex + audio task stack (SRAM) */
    ConsoleUart_Owned   console;     /* Step B2c+: non-blocking UART menu input */
    IdentityNvs_Owned   identity;    /* Step B4+: key + local config (secrets, SRAM) */
    WifiStation_Owned   wifi;        /* Step B4+ */
    B4Intercom_Owned    intercom;    /* Step B4b */
    B5Panel_Owned       panel;       /* Step B5b */
    StaticTask_t        core_task_tcb;
    StackType_t         core_task_stack[BRINGUP_CORE_TASK_STACK_BYTES / sizeof(StackType_t)];
} EspInternalRuntime_Owned;

/* Step B3: large, non-real-time buffers. PSRAM is allowed (Invariant #3)
 * because only the bring-up task touches them: no ISR, no DMA. */
typedef struct {
    LoopbackRecorder_Owned recorder; /* 2.0 s PCM, ~192 KB */
    OpusEncoder_Owned      encoder;  /* 64 KB */
    OpusDecoder_Owned      decoder;  /* 40 KB */
    EncodedFrame_Owned     packet;   /* Scratch for the Opus loopback */
    PcmFrame_Owned         decoded;  /* Scratch for the Opus loopback */
} EspPsramCaptureArena_Owned;

/* Messages phase 1: received talks + their player. PSRAM is allowed (Invariant
 * #3): only the bring-up task touches it, no ISR / DMA. RAM only, never flash. */
typedef struct {
    MessageInbox_Owned  inbox;   /* ~1.2 MB: 1 MB Opus ring + frame index */
    MessagePlayer_Owned player;  /* Own Opus decoder (40 KB) */
} EspPsramMessagesArena_Owned;

/* Binds the static, program-lifetime arenas for the bring-up task */
typedef struct {
    EspSramAudioArena_Owned    *sram_audio;
    EspInternalRuntime_Owned   *rt;
    EspPsramAppArena_Owned     *psram_app;
    EspPsramCaptureArena_Owned *psram_capture;
    EspPsramMessagesArena_Owned *psram_messages;
    const BoardDescriptor      *board;
} BringupTaskContext_Owned;

/* Step B3 bring-up task-local state (lives on the 32 KB SRAM task stack) */
typedef struct {
    AudioDsp_Owned dsp;          /* 150 Hz HPF + AGC on every captured frame */
    MicSourceMode  source;
    bool           codec_ready;
    bool           is_initialized;
} B3Capture_Owned;

/* Step B2: B2a (clock, I2C scan, PDN# proof) -> B2b (PLAY + 440 Hz) -> B2c
 * (UART menu: chime, tone, volume, mute, register dump, I2C fault test).
 * Never returns. */
[[noreturn]] void BringupB2_run(BringupTaskContext_Owned *ctx);

/* ---- Step B3 (bringup_b3_capture.c), driven from the B2 menu loop ---- */

/* Opus + recorder init, mic detection self-test (A3.0), source selection */
void BringupB3_init(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3);

void BringupB3_print_menu(void);

/* Handles B3 keys [l] [o] [s] [v]; returns false for keys it does not own */
NODISCARD bool BringupB3_handle_key(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3,
                                    ConsoleKey key);

/* SW4 pressed: record while held (max 2.0 s), then play back */
void BringupB3_on_sw4_pressed(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3);

/* ---- Step B4a (bringup_b4_network.c) ---- */

typedef struct {
    WifiState last_state;
    uint32_t  last_disconnects;
    bool      is_initialized;
} B4Network_Owned;

/* Prints identity/config, starts Wi-Fi if credentials are stored */
void BringupB4_init(BringupTaskContext_Owned *ctx, B4Network_Owned *b4);

/* Every loop iteration (~20 ms): Wi-Fi reconnect + state-change logging */
void BringupB4_poll(BringupTaskContext_Owned *ctx, B4Network_Owned *b4);

void BringupB4_print_menu(void);

/* Handles [w] [S] [n] [k] [a] [i] [F]; returns false for keys it does not own */
NODISCARD bool BringupB4_handle_key(BringupTaskContext_Owned *ctx, B4Network_Owned *b4,
                                    ConsoleKey key);

/* ---- Step B4b live intercom (bringup_b4_intercom.c) ---- */

/* Starts the encrypted intercom (IntercomCore + discovery + speech). Needs B4a. */
NODISCARD bool BringupB4_intercom_start(BringupTaskContext_Owned *ctx);
void BringupB4_intercom_stop(BringupTaskContext_Owned *ctx);
NODISCARD bool BringupB4_intercom_is_active(const BringupTaskContext_Owned *ctx);

/* One 20 ms intercom iteration, paced by the I2S microphone clock */
void BringupB4_intercom_iteration(BringupTaskContext_Owned *ctx);

/* 5 s status line while the intercom runs */
void BringupB4_intercom_status(BringupTaskContext_Owned *ctx);

void BringupB4_intercom_print_menu(void);

/* While the intercom runs it owns ALL keys (audio paths are in use) */
void BringupB4_intercom_handle_key(BringupTaskContext_Owned *ctx, B4Network_Owned *b4, ConsoleKey key);

/* ---- Step B5b button panel & LEDs (bringup_b5_panel.c) ---- */

/* Detects the MCP23017 and the WS2812 chain, runs the 300 ms boot lamp test */
void BringupB5_init(BringupTaskContext_Owned *ctx);

/* Every loop iteration outside the intercom: buttons, LEDs, 1 s supervision */
void BringupB5_poll(BringupTaskContext_Owned *ctx);

void BringupB5_print_menu(void);

/* B5c, shared with the intercom loop: 1 s supervision + one debounced button
 * sample. *out_lost is true when the expander could not be read (every held
 * button is then reported as released). No panel: empty events. */
NODISCARD PanelButtonEvents BringupB5_sample(BringupTaskContext_Owned *ctx, bool *out_lost);

/* LEDs + red MIC-ON lamp; each is only written when it changes */
void BringupB5_show(BringupTaskContext_Owned *ctx, PanelLedStatus status, bool mic_on);
void BringupB5_dark(BringupTaskContext_Owned *ctx);

/* One status line (5 s window): I2C timing, errors, recoveries, LED frames */
void BringupB5_status(BringupTaskContext_Owned *ctx);

/* Handles [e] (live panel test) and [E] (LED walk + current measurement) */
NODISCARD bool BringupB5_handle_key(BringupTaskContext_Owned *ctx, ConsoleKey key);

#endif /* UHURA_PLATFORM_ESP32_BRINGUP_H */
