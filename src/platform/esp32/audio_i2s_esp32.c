#include "platform/esp32/audio_i2s_esp32.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_memory_utils.h"

#include <string.h>

enum {
    AUDIO_I2S_BLOCK_BYTES = AUDIO_I2S_WORDS_PER_BLOCK * sizeof(int32_t), /* 7680 B */
    PCM16_TO_SLOT32_SCALE = 65536                                         /* << 16 */
};

static_assert(AUDIO_I2S_BLOCK_BYTES == 7680U, "20 ms of 48 kHz 2x32-bit stereo is 7680 B");
static_assert(32767 * PCM16_TO_SLOT32_SCALE <= INT32_MAX, "PCM16 -> slot32 must not overflow");

NODISCARD static gpio_num_t opt_pin_to_idf(OptGpioPin opt) {
    return OptGpioPin_is_present(opt) ? (gpio_num_t)opt.pin : I2S_GPIO_UNUSED;
}

/* Mono PCM16 -> both 32-bit I2S slots, MSB-aligned (multiply: no shift of negatives) */
static void expand_mono_to_stereo_slots(AudioI2s_Owned *ctx) {
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const int32_t slot = (int32_t)ctx->play_frame.samples[i] * PCM16_TO_SLOT32_SCALE;
        ctx->tx_words[(i * AUDIO_I2S_SLOTS) + 0U] = slot;
        ctx->tx_words[(i * AUDIO_I2S_SLOTS) + 1U] = slot;
    }
}

static void fill_next_tx_block(AudioI2s_Owned *ctx) {
    const RingStatus st = SpscPcmRing_pop_move(ctx->playback_ring, &ctx->play_frame);
    if (st == RING_OK && ctx->play_frame.is_valid) {
        expand_mono_to_stereo_slots(ctx);
        ctx->play_frame = (PcmFrame_Owned){0}; /* Frame consumed: invalidate */
        ctx->last_block_was_audio = true;
        atomic_fetch_add_explicit(&ctx->counters.tx_audio_blocks, 1U, memory_order_relaxed);
    } else {
        memset(ctx->tx_words, 0, sizeof(ctx->tx_words));
        atomic_fetch_add_explicit(&ctx->counters.tx_silence_blocks, 1U, memory_order_relaxed);
        if (ctx->last_block_was_audio) {
            atomic_fetch_add_explicit(&ctx->counters.audio_to_silence, 1U, memory_order_relaxed);
        }
        ctx->last_block_was_audio = false;
    }
}

NODISCARD static MicSlot source_to_slot(MicSourceMode src) {
    return (src == MIC_SOURCE_I2S_RIGHT) ? MIC_SLOT_RIGHT : MIC_SLOT_LEFT;
}

static void render_synth(AudioI2s_Owned *ctx) {
    if (!ToneSynth_is_active(&ctx->synth)) {
        const ToneSynthError err = ToneSynth_start(&ctx->synth, (ToneParams){
            .freq     = { .hz = (uint16_t)AUDIO_SYNTH_FREQ_HZ },
            .duration = { .ms = AUDIO_SYNTH_SEGMENT_MS },
            .fade     = { .ms = 5U },
            .peak     = { .q15 = (uint16_t)AUDIO_SYNTH_PEAK_Q15 }
        });
        assert(err == TONE_SYNTH_OK);
        (void)err;
    }
    (void)ToneSynth_render(&ctx->synth, PcmFrame_loan_mut(&ctx->cap_frame));
}

/* Measures both slots, then (if the gate is open) converts + pushes one block */
static void process_capture_block(AudioI2s_Owned *ctx) {
    const I2sStereoWords_Loaned words = {
        .words = ctx->rx_words, .frames = (size_t)UHURA_SAMPLES_PER_FRAME
    };
    for (uint32_t slot = 0U; slot < 2U; ++slot) {
        const I2sSlotActivity act = I2sPcm_slot_activity(words, (MicSlot)slot);
        atomic_store_explicit(&ctx->counters.slot_last_peak24[slot], act.peak_abs24,
                              memory_order_relaxed);
        if (act.nonzero_samples > 0U) {
            atomic_fetch_add_explicit(&ctx->counters.slot_nonzero_blocks[slot], 1U,
                                      memory_order_relaxed);
        }
    }

    if (atomic_load_explicit(&ctx->capture_gate, memory_order_acquire) != (uint8_t)CAPTURE_GATE_ON) {
        return;
    }

    PcmFrame_init_silence(&ctx->cap_frame);
    const MicSourceMode src =
        (MicSourceMode)atomic_load_explicit(&ctx->mic_source, memory_order_relaxed);
    if (src == MIC_SOURCE_SYNTH_TONE) {
        render_synth(ctx);
    } else {
        I2sPcm_extract_mono(words, source_to_slot(src), ctx->mic_pre_gain,
                            PcmFrame_loan_mut(&ctx->cap_frame));
    }

    if (SpscPcmRing_push_move(ctx->capture_ring, &ctx->cap_frame) == RING_OK) {
        atomic_fetch_add_explicit(&ctx->counters.cap_blocks, 1U, memory_order_relaxed);
    } else {
        atomic_fetch_add_explicit(&ctx->counters.cap_overruns, 1U, memory_order_relaxed);
    }
}

static void audio_io_task(void *arg) {
    AudioI2s_Owned *ctx = (AudioI2s_Owned *)arg;
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    i2s_chan_handle_t tx = (i2s_chan_handle_t)ctx->idf_tx_chan;
    i2s_chan_handle_t rx = (i2s_chan_handle_t)ctx->idf_rx_chan;

    /* Real-time task main loop: runs for the device lifetime, paced by the I2S
     * DMA clock (each iteration = one 20 ms block). Every wait is bounded. */
    for (;;) {
        fill_next_tx_block(ctx);

        size_t written = 0U;
        const esp_err_t werr = i2s_channel_write(
            tx, ctx->tx_words, sizeof(ctx->tx_words), &written, AUDIO_I2S_IO_TIMEOUT_MS);
        if (werr != ESP_OK || written != sizeof(ctx->tx_words)) {
            atomic_fetch_add_explicit(&ctx->counters.io_errors, 1U, memory_order_relaxed);
        }
        atomic_fetch_add_explicit(&ctx->counters.tx_blocks, 1U, memory_order_relaxed);

        if (rx != NULL) {
            size_t read = 0U;
            const esp_err_t rerr = i2s_channel_read(
                rx, ctx->rx_words, sizeof(ctx->rx_words), &read, AUDIO_I2S_IO_TIMEOUT_MS);
            if (rerr != ESP_OK || read != sizeof(ctx->rx_words)) {
                atomic_fetch_add_explicit(&ctx->counters.io_errors, 1U, memory_order_relaxed);
            } else {
                atomic_fetch_add_explicit(&ctx->counters.rx_blocks, 1U, memory_order_relaxed);
                process_capture_block(ctx);
            }
        }
    }
}

NODISCARD AudioI2sError AudioI2s_init(AudioI2s_Owned *ctx, AudioI2sInitParams params) {
    assert(ctx != NULL);
    assert(params.board != NULL);
    assert(params.playback_ring != NULL);
    assert(params.playback_ring->is_initialized);
    assert(params.capture_ring != NULL);
    assert(params.capture_ring->is_initialized);
    assert(params.capture_ring != params.playback_ring);
    assert(MicPreGain_is_valid(params.board->mic_pre_gain));

    *ctx = (AudioI2s_Owned){0};

    /* Invariant #3: audio buffers, task stack and ring must never live in PSRAM */
    if (!esp_ptr_internal(ctx) || !esp_ptr_internal(params.playback_ring) ||
        !esp_ptr_internal(params.capture_ring)) {
        return AUDIO_I2S_ERR_NOT_IN_SRAM;
    }

    const BoardDescriptor *board = params.board;
    const bool has_din = OptGpioPin_is_present(board->i2s_din);

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num         = AUDIO_I2S_DMA_DESC_NUM;
    chan_cfg.dma_frame_num        = AUDIO_I2S_DMA_FRAME_NUM;
    chan_cfg.auto_clear_after_cb  = true; /* Underrun -> zeros, never a repeated buffer */
    chan_cfg.auto_clear_before_cb = true;

    i2s_chan_handle_t tx = NULL;
    i2s_chan_handle_t rx = NULL;
    if (i2s_new_channel(&chan_cfg, &tx, has_din ? &rx : NULL) != ESP_OK || tx == NULL) {
        return AUDIO_I2S_ERR_CHANNEL_CREATE;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(UHURA_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = opt_pin_to_idf(board->i2s_mclk),
            .bclk = (gpio_num_t)board->i2s_bclk.pin,
            .ws   = (gpio_num_t)board->i2s_ws.pin,
            .dout = (gpio_num_t)board->i2s_dout.pin,
            .din  = opt_pin_to_idf(board->i2s_din),
            .invert_flags = { .mclk_inv = 0U, .bclk_inv = 0U, .ws_inv = 0U }
        }
    };
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL; /* Exact 48.000 kHz for the TAS5805M PLL */

    if (i2s_channel_init_std_mode(tx, &std_cfg) != ESP_OK) {
        return AUDIO_I2S_ERR_STD_MODE_INIT;
    }
    if (rx != NULL && i2s_channel_init_std_mode(rx, &std_cfg) != ESP_OK) {
        return AUDIO_I2S_ERR_STD_MODE_INIT;
    }
    if (rx != NULL) {
        /* ICS-43434 datasheet: SD needs a pull-down to discharge the tri-stated line.
         * Absent mic -> exact zeros, which makes mic detection deterministic. */
        const gpio_num_t din = (gpio_num_t)board->i2s_din.pin;
        if (gpio_pullup_dis(din) != ESP_OK || gpio_pulldown_en(din) != ESP_OK) {
            return AUDIO_I2S_ERR_STD_MODE_INIT;
        }
    }

    ctx->idf_tx_chan    = (void *)tx;
    ctx->idf_rx_chan    = (void *)rx;
    ctx->playback_ring  = params.playback_ring;
    ctx->capture_ring   = params.capture_ring;
    ctx->mic_pre_gain   = board->mic_pre_gain;
    ToneSynth_init(&ctx->synth);
    atomic_store_explicit(&ctx->mic_source, (uint8_t)MIC_SOURCE_SYNTH_TONE, memory_order_relaxed);
    atomic_store_explicit(&ctx->capture_gate, (uint8_t)CAPTURE_GATE_OFF, memory_order_relaxed);
    ctx->is_running     = false;
    ctx->is_initialized = true;
    return AUDIO_I2S_OK;
}

NODISCARD AudioI2sError AudioI2s_start(AudioI2s_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_initialized) {
        return AUDIO_I2S_ERR_NOT_INITIALIZED;
    }
    assert(!ctx->is_running);

    i2s_chan_handle_t tx = (i2s_chan_handle_t)ctx->idf_tx_chan;
    i2s_chan_handle_t rx = (i2s_chan_handle_t)ctx->idf_rx_chan;

    /* Preload TX DMA with exact zeros so the very first BCLK edges carry silence */
    memset(ctx->tx_words, 0, sizeof(ctx->tx_words));
    size_t loaded = 0U;
    (void)i2s_channel_preload_data(tx, ctx->tx_words, sizeof(ctx->tx_words), &loaded);

    if (rx != NULL && i2s_channel_enable(rx) != ESP_OK) {
        return AUDIO_I2S_ERR_ENABLE;
    }
    if (i2s_channel_enable(tx) != ESP_OK) {
        return AUDIO_I2S_ERR_ENABLE;
    }

    TaskHandle_t h = xTaskCreateStaticPinnedToCore(
        audio_io_task,
        "uhura_audio",
        (uint32_t)(AUDIO_IO_TASK_STACK_BYTES / sizeof(StackType_t)),
        (void *)ctx,
        AUDIO_IO_TASK_PRIORITY,
        ctx->task_stack,
        &ctx->task_tcb,
        AUDIO_IO_TASK_CORE
    );
    if (h == NULL) {
        return AUDIO_I2S_ERR_TASK_CREATE;
    }

    ctx->is_running = true;
    return AUDIO_I2S_OK;
}

NODISCARD AudioI2sStats AudioI2s_stats(const AudioI2s_Owned *ctx) {
    assert(ctx != NULL);
    return (AudioI2sStats){
        .tx_blocks         = atomic_load_explicit(&ctx->counters.tx_blocks, memory_order_relaxed),
        .tx_audio_blocks   = atomic_load_explicit(&ctx->counters.tx_audio_blocks,
                                                  memory_order_relaxed),
        .tx_silence_blocks = atomic_load_explicit(&ctx->counters.tx_silence_blocks,
                                                  memory_order_relaxed),
        .audio_to_silence  = atomic_load_explicit(&ctx->counters.audio_to_silence,
                                                  memory_order_relaxed),
        .rx_blocks         = atomic_load_explicit(&ctx->counters.rx_blocks, memory_order_relaxed),
        .cap_blocks        = atomic_load_explicit(&ctx->counters.cap_blocks, memory_order_relaxed),
        .cap_overruns      = atomic_load_explicit(&ctx->counters.cap_overruns, memory_order_relaxed),
        .io_errors         = atomic_load_explicit(&ctx->counters.io_errors, memory_order_relaxed)
    };
}

NODISCARD AudioI2sSlotStats AudioI2s_slot_stats(const AudioI2s_Owned *ctx) {
    assert(ctx != NULL);
    AudioI2sSlotStats st = {0};
    for (uint32_t slot = 0U; slot < 2U; ++slot) {
        st.nonzero_blocks[slot] = atomic_load_explicit(&ctx->counters.slot_nonzero_blocks[slot],
                                                       memory_order_relaxed);
        st.last_peak24[slot]    = atomic_load_explicit(&ctx->counters.slot_last_peak24[slot],
                                                       memory_order_relaxed);
    }
    return st;
}

void AudioI2s_set_mic_source(AudioI2s_Owned *ctx, MicSourceMode source) {
    assert(ctx != NULL);
    assert(source == MIC_SOURCE_SYNTH_TONE || source == MIC_SOURCE_I2S_LEFT ||
           source == MIC_SOURCE_I2S_RIGHT);
    atomic_store_explicit(&ctx->mic_source, (uint8_t)source, memory_order_relaxed);
}

void AudioI2s_set_capture(AudioI2s_Owned *ctx, CaptureGate gate) {
    assert(ctx != NULL);
    atomic_store_explicit(&ctx->capture_gate, (uint8_t)gate, memory_order_release);
}

NODISCARD CaptureGate AudioI2s_capture_gate(const AudioI2s_Owned *ctx) {
    assert(ctx != NULL);
    return (CaptureGate)atomic_load_explicit(&ctx->capture_gate, memory_order_acquire);
}
