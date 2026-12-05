#include "platform/esp32/audio_i2s_esp32.h"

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
            /* Step B2: RX is drained & discarded (proves duplex clock); used in Step B3 */
            size_t read = 0U;
            const esp_err_t rerr = i2s_channel_read(
                rx, ctx->rx_words, sizeof(ctx->rx_words), &read, AUDIO_I2S_IO_TIMEOUT_MS);
            if (rerr != ESP_OK || read != sizeof(ctx->rx_words)) {
                atomic_fetch_add_explicit(&ctx->counters.io_errors, 1U, memory_order_relaxed);
            } else {
                atomic_fetch_add_explicit(&ctx->counters.rx_blocks, 1U, memory_order_relaxed);
            }
        }
    }
}

NODISCARD AudioI2sError AudioI2s_init(AudioI2s_Owned *ctx, AudioI2sInitParams params) {
    assert(ctx != NULL);
    assert(params.board != NULL);
    assert(params.playback_ring != NULL);
    assert(params.playback_ring->is_initialized);

    *ctx = (AudioI2s_Owned){0};

    /* Invariant #3: audio buffers, task stack and ring must never live in PSRAM */
    if (!esp_ptr_internal(ctx) || !esp_ptr_internal(params.playback_ring)) {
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

    ctx->idf_tx_chan    = (void *)tx;
    ctx->idf_rx_chan    = (void *)rx;
    ctx->playback_ring  = params.playback_ring;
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
        .io_errors         = atomic_load_explicit(&ctx->counters.io_errors, memory_order_relaxed)
    };
}
