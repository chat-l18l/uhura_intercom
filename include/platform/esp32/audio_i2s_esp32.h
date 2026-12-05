#ifndef UHURA_PLATFORM_ESP32_AUDIO_I2S_H
#define UHURA_PLATFORM_ESP32_AUDIO_I2S_H

#include "core/spsc_pcm_ring.h"
#include "core/tone_synth.h"
#include "platform/esp32/board_profile.h"
#include "platform/esp32/i2s_pcm_convert.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdatomic.h>

/* =========================================================================
 * I2S0 Full-Duplex Audio I/O Owner (AGENTS.md Rule 1, 2, 4, 5 & Invariant #3)
 *
 * - One I2S0 controller, TX + RX created together (shared BCLK/WS), so adding
 *   the microphone in Step B3 never has to stop the clock (= no pop).
 * - 48 kHz Philips I2S, 2 x 32-bit slots -> BCLK = 64 x fs = 3.072 MHz, clocked
 *   from the ESP32 APLL for an exact 48.000 kHz frame rate.
 * - TX DMA auto-clear: on any underrun the hardware sends digital zeros instead
 *   of repeating the last DMA buffer (repeating = audible buzz).
 * - A dedicated static FreeRTOS task (Core 1, internal-SRAM stack) pops mono
 *   PcmFrame_Owned blocks from the playback ring and writes them to both slots;
 *   with an empty ring it writes exact zeros so the TAS5805M PLL never loses
 *   its clock.
 *
 * - Step B3 capture: every RX block is measured per slot (absent mic + GPIO13
 *   pull-down = exact zeros). While capture is enabled the selected source
 *   (left slot U7, right slot U8, or a synthetic 440 Hz tone for boards
 *   without a mic) is converted to mono PCM16 with the board's pre-gain and
 *   pushed into the capture SPSC ring; a full ring drops + counts, never waits.
 *
 * The whole AudioI2s_Owned (conversion buffers, task stack & TCB) must live in
 * internal SRAM; AudioI2s_init() asserts this with esp_ptr_internal().
 * ========================================================================= */

enum {
    AUDIO_I2S_SLOTS               = 2U,     /* Stereo frame: Left + Right slot */
    AUDIO_I2S_WORDS_PER_BLOCK     = UHURA_SAMPLES_PER_FRAME * AUDIO_I2S_SLOTS, /* 20 ms */
    AUDIO_I2S_DMA_DESC_NUM        = 6U,
    AUDIO_I2S_DMA_FRAME_NUM       = 240U,   /* 6 x 240 frames = 30 ms DMA jitter cushion */
    AUDIO_I2S_IO_TIMEOUT_MS       = 100U,   /* > 20 ms block period, bounds every DMA wait */
    AUDIO_IO_TASK_STACK_BYTES     = 8192U,
    AUDIO_IO_TASK_PRIORITY        = 18U,    /* Below IDF ipc/esp_timer, above app tasks */
    AUDIO_IO_TASK_CORE            = 1,
    AUDIO_SYNTH_FREQ_HZ           = 440U,
    AUDIO_SYNTH_PEAK_Q15          = 3277U,  /* -20 dBFS: a "speaking voice" level */
    AUDIO_SYNTH_SEGMENT_MS        = 10000U  /* Restarted (with fades) every 10 s */
};

typedef enum {
    CAPTURE_GATE_OFF = 0, /* RX still measured per slot, nothing pushed */
    CAPTURE_GATE_ON  = 1
} CaptureGate;

static_assert(AUDIO_I2S_DMA_FRAME_NUM * AUDIO_I2S_SLOTS * sizeof(int32_t) <= 4092U,
              "ESP32 I2S DMA buffer must stay <= 4092 bytes per descriptor");
static_assert((AUDIO_I2S_DMA_DESC_NUM * AUDIO_I2S_DMA_FRAME_NUM) >= UHURA_SAMPLES_PER_FRAME,
              "DMA ring must hold at least one full 20 ms block");

typedef enum {
    AUDIO_I2S_OK = 0,
    AUDIO_I2S_ERR_INVALID_ARG,
    AUDIO_I2S_ERR_NOT_IN_SRAM,
    AUDIO_I2S_ERR_CHANNEL_CREATE,
    AUDIO_I2S_ERR_STD_MODE_INIT,
    AUDIO_I2S_ERR_ENABLE,
    AUDIO_I2S_ERR_TASK_CREATE,
    AUDIO_I2S_ERR_NOT_INITIALIZED
} AudioI2sError;

/* Written only by the audio task, read by any task via AudioI2s_stats() */
typedef struct {
    _Atomic uint32_t tx_blocks;          /* 20 ms blocks handed to TX DMA */
    _Atomic uint32_t tx_audio_blocks;    /* ...of which popped from the playback ring */
    _Atomic uint32_t tx_silence_blocks;  /* ...of which digital zeros (ring empty) */
    _Atomic uint32_t audio_to_silence;   /* Audio block followed by a zero block: one per
                                          * finished sound, MORE means a mid-sound underrun */
    _Atomic uint32_t rx_blocks;          /* 20 ms blocks read from RX DMA */
    _Atomic uint32_t cap_blocks;         /* Converted blocks pushed to the capture ring */
    _Atomic uint32_t cap_overruns;       /* Capture ring full: block dropped */
    _Atomic uint32_t slot_nonzero_blocks[2]; /* Per slot (L, R): blocks with any non-zero sample */
    _Atomic uint32_t slot_last_peak24[2];    /* Per slot: peak |sample| of the last block (24-bit) */
    _Atomic uint32_t io_errors;          /* Short/failed DMA read or write */
} AudioI2sCounters;

typedef struct {
    uint32_t tx_blocks;
    uint32_t tx_audio_blocks;
    uint32_t tx_silence_blocks;
    uint32_t audio_to_silence;
    uint32_t rx_blocks;
    uint32_t cap_blocks;
    uint32_t cap_overruns;
    uint32_t io_errors;
} AudioI2sStats;

typedef struct {
    uint32_t nonzero_blocks[2]; /* Index MIC_SLOT_LEFT / MIC_SLOT_RIGHT */
    uint32_t last_peak24[2];
} AudioI2sSlotStats;

typedef struct {
    const BoardDescriptor *board;
    /* Consumer end of the playback SPSC ring. The ring must live in a static
     * internal-SRAM arena (program lifetime); this is a binding, not a loan. */
    SpscPcmRing_Owned     *playback_ring;
    SpscPcmRing_Owned     *capture_ring;  /* Producer end; same static-SRAM rule */
} AudioI2sInitParams;

typedef struct {
    void              *idf_tx_chan;   /* Opaque i2s_chan_handle_t */
    void              *idf_rx_chan;   /* Opaque i2s_chan_handle_t (NULL if board has no DIN) */
    SpscPcmRing_Owned *playback_ring; /* Static-lifetime SRAM ring (see AudioI2sInitParams) */
    SpscPcmRing_Owned *capture_ring;  /* Static-lifetime SRAM ring (producer end) */
    PcmFrame_Owned     play_frame;
    PcmFrame_Owned     cap_frame;     /* Audio-task private */
    ToneSynth_Owned    synth;         /* Audio-task private: MIC_SOURCE_SYNTH_TONE */
    MicPreGainDb       mic_pre_gain;
    _Atomic uint8_t    mic_source;    /* MicSourceMode, set by the bring-up task */
    _Atomic uint8_t    capture_gate;  /* CaptureGate, set by the bring-up task */
    bool               last_block_was_audio; /* Audio-task private */
    int32_t            tx_words[AUDIO_I2S_WORDS_PER_BLOCK];
    int32_t            rx_words[AUDIO_I2S_WORDS_PER_BLOCK];
    AudioI2sCounters   counters;
    StaticTask_t       task_tcb;
    StackType_t        task_stack[AUDIO_IO_TASK_STACK_BYTES / sizeof(StackType_t)];
    bool               is_running;
    bool               is_initialized;
} AudioI2s_Owned;

/* Creates TX(+RX) on I2S0 in standard Philips mode. Clock is NOT running yet. */
NODISCARD AudioI2sError AudioI2s_init(AudioI2s_Owned *ctx, AudioI2sInitParams params);

/* Enables the channels (clock starts, TX sends zeros) and spawns the audio task.
 * Called once at boot; channels and task are never torn down afterwards. */
NODISCARD AudioI2sError AudioI2s_start(AudioI2s_Owned *ctx);

NODISCARD AudioI2sStats AudioI2s_stats(const AudioI2s_Owned *ctx);

NODISCARD AudioI2sSlotStats AudioI2s_slot_stats(const AudioI2s_Owned *ctx);

/* Selects what the capture path delivers (takes effect at the next 20 ms block) */
void AudioI2s_set_mic_source(AudioI2s_Owned *ctx, MicSourceMode source);

/* Opens/closes the capture path. The consumer drains the ring before opening. */
void AudioI2s_set_capture(AudioI2s_Owned *ctx, CaptureGate gate);

NODISCARD CaptureGate AudioI2s_capture_gate(const AudioI2s_Owned *ctx);

#endif /* UHURA_PLATFORM_ESP32_AUDIO_I2S_H */
