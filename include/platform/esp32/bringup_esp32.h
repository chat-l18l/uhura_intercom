#ifndef UHURA_PLATFORM_ESP32_BRINGUP_H
#define UHURA_PLATFORM_ESP32_BRINGUP_H

#include "core/intercom_core.h"
#include "core/spsc_pcm_ring.h"
#include "core/switchboard_client.h"
#include "platform/esp32/amp_tas5805m.h"
#include "platform/esp32/audio_i2s_esp32.h"
#include "platform/esp32/board_profile.h"
#include "platform/esp32/console_uart_esp32.h"
#include "platform/esp32/i2c_bus_esp32.h"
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
    StaticTask_t        core_task_tcb;
    StackType_t         core_task_stack[BRINGUP_CORE_TASK_STACK_BYTES / sizeof(StackType_t)];
} EspInternalRuntime_Owned;

/* Binds the static, program-lifetime arenas for the bring-up task */
typedef struct {
    EspSramAudioArena_Owned  *sram_audio;
    EspInternalRuntime_Owned *rt;
    EspPsramAppArena_Owned   *psram_app;
    const BoardDescriptor    *board;
} BringupTaskContext_Owned;

/* Step B2: B2a (clock, I2C scan, PDN# proof) -> B2b (PLAY + 440 Hz) -> B2c
 * (UART menu: chime, tone, volume, mute, register dump, I2C fault test).
 * Never returns. */
[[noreturn]] void BringupB2_run(BringupTaskContext_Owned *ctx);

#endif /* UHURA_PLATFORM_ESP32_BRINGUP_H */
