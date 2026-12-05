#ifndef UHURA_PLATFORM_ESP32_BRINGUP_H
#define UHURA_PLATFORM_ESP32_BRINGUP_H

#include "core/audio_dsp.h"
#include "core/intercom_core.h"
#include "core/loopback_recorder.h"
#include "core/opus_codec.h"
#include "core/spsc_pcm_ring.h"
#include "core/switchboard_client.h"
#include "platform/esp32/amp_tas5805m.h"
#include "platform/esp32/audio_i2s_esp32.h"
#include "platform/esp32/board_profile.h"
#include "platform/esp32/console_uart_esp32.h"
#include "platform/esp32/i2c_bus_esp32.h"
#include "platform/esp32/identity_nvs_esp32.h"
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

typedef struct {
    BoardSafeBoot_Owned safe_boot;
    PowerSense_Owned    power_sense;
    I2cBus_Owned        i2c_bus;     /* Step B2+: single owner of the shared I2C bus */
    Tas5805mAmp_Owned   amp;         /* Step B2+: TAS5805M (Louder-ESP32) */
    AudioI2s_Owned      audio_i2s;   /* Step B2+: I2S0 duplex + audio task stack (SRAM) */
    ConsoleUart_Owned   console;     /* Step B2c+: non-blocking UART menu input */
    IdentityNvs_Owned   identity;    /* Step B4+: key + local config (secrets, SRAM) */
    WifiStation_Owned   wifi;        /* Step B4+ */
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

/* Binds the static, program-lifetime arenas for the bring-up task */
typedef struct {
    EspSramAudioArena_Owned    *sram_audio;
    EspInternalRuntime_Owned   *rt;
    EspPsramAppArena_Owned     *psram_app;
    EspPsramCaptureArena_Owned *psram_capture;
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

#endif /* UHURA_PLATFORM_ESP32_BRINGUP_H */
