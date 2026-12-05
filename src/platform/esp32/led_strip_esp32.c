#include "platform/esp32/led_strip_esp32.h"

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#include <string.h>

NODISCARD static size_t rmt_symbols_for(uint8_t led_count) {
    /* Whole frame + spare, rounded up to whole 64-symbol blocks */
    const size_t need   = (size_t)led_count * UHURA_WS2812_BITS_PER_LED + 1U;
    const size_t blocks = (need + LED_STRIP_RMT_BLOCK_SYMBOLS - 1U) / LED_STRIP_RMT_BLOCK_SYMBOLS;
    const size_t syms   = blocks * LED_STRIP_RMT_BLOCK_SYMBOLS;
    assert(syms <= UHURA_ESP32_RMT_SYMBOLS);
    return syms;
}

NODISCARD LedStripError LedStrip_init(LedStrip_Owned *ctx, const BoardDescriptor *board) {
    assert(ctx != NULL);
    assert(board != NULL);

    memset(ctx, 0, sizeof(*ctx));
    if ((board->led_layout == NULL) || !OptGpioPin_is_present(board->led_strip_pin)) {
        return LED_STRIP_ERR_ABSENT;
    }
    if (!PanelLedLayout_is_valid(board->led_layout) || (board->led_layout->count == 0U)) {
        return LED_STRIP_ERR_BAD_LAYOUT;
    }
    ctx->led_count = board->led_layout->count;

    const rmt_tx_channel_config_t chan_cfg = {
        .gpio_num          = (gpio_num_t)board->led_strip_pin.pin,
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = LED_STRIP_RMT_RESOLUTION_HZ,
        .mem_block_symbols = rmt_symbols_for(ctx->led_count),
        .trans_queue_depth = 1U,
        .intr_priority     = 0,
        .flags             = { .invert_out = 0U, .with_dma = 0U, .init_level = 0U }
    };
    rmt_channel_handle_t chan = NULL;
    if (rmt_new_tx_channel(&chan_cfg, &chan) != ESP_OK) {
        return LED_STRIP_ERR_RMT;
    }

    const rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .level0 = 1U, .duration0 = LED_STRIP_T0H_TICKS, .level1 = 0U, .duration1 = LED_STRIP_T0L_TICKS },
        .bit1 = { .level0 = 1U, .duration0 = LED_STRIP_T1H_TICKS, .level1 = 0U, .duration1 = LED_STRIP_T1L_TICKS },
        .flags = { .msb_first = 1U } /* WS2812B: high bit first */
    };
    rmt_encoder_handle_t enc = NULL;
    if (rmt_new_bytes_encoder(&enc_cfg, &enc) != ESP_OK) {
        (void)rmt_del_channel(chan);
        return LED_STRIP_ERR_RMT;
    }
    if (rmt_enable(chan) != ESP_OK) {
        (void)rmt_del_encoder(enc);
        (void)rmt_del_channel(chan);
        return LED_STRIP_ERR_RMT;
    }

    ctx->rmt_channel    = chan;
    ctx->rmt_encoder    = enc;
    ctx->last_tx_end_us = esp_timer_get_time();
    ctx->is_initialized = true;
    return LED_STRIP_OK;
}

NODISCARD LedStripError LedStrip_show(LedStrip_Owned *ctx, const LedFrame_Owned *frame) {
    assert(ctx != NULL);
    assert(frame != NULL);
    if (!ctx->is_initialized) {
        return LED_STRIP_ERR_NOT_INITIALIZED;
    }
    assert(frame->count == ctx->led_count);

    const ByteSlice_Loaned bytes = LedFrame_encode_grb(frame, (ByteSliceMut_Loaned){
        .data = ctx->grb, .len = 0U, .capacity = sizeof(ctx->grb) });
    assert(bytes.len == (size_t)ctx->led_count * UHURA_WS2812_BYTES_PER_LED);

    /* Reset gap: the line must have been LOW for >= 300 us since the last frame */
    const int64_t since = esp_timer_get_time() - ctx->last_tx_end_us;
    if (since < (int64_t)LED_STRIP_RESET_US) {
        esp_rom_delay_us((uint32_t)((int64_t)LED_STRIP_RESET_US - since));
    }

    const rmt_transmit_config_t tx_cfg = { .loop_count = 0, .flags = { .eot_level = 0U } };
    rmt_channel_handle_t chan = (rmt_channel_handle_t)ctx->rmt_channel;
    if ((rmt_transmit(chan, (rmt_encoder_handle_t)ctx->rmt_encoder, bytes.data, bytes.len, &tx_cfg) != ESP_OK) ||
        (rmt_tx_wait_all_done(chan, (int)LED_STRIP_TX_TIMEOUT_MS) != ESP_OK)) {
        ++ctx->tx_errors;
        ctx->last_tx_end_us = esp_timer_get_time();
        return LED_STRIP_ERR_TX;
    }
    ctx->last_tx_end_us = esp_timer_get_time();
    ++ctx->frames_sent;
    return LED_STRIP_OK;
}

NODISCARD const char *LedStripError_name(LedStripError err) {
    switch (err) {
        case LED_STRIP_OK:                  return "ok";
        case LED_STRIP_ERR_ABSENT:          return "geen LED-keten op dit board";
        case LED_STRIP_ERR_BAD_LAYOUT:      return "ongeldige LED-indeling";
        case LED_STRIP_ERR_RMT:             return "RMT-kanaal/encoder fout";
        case LED_STRIP_ERR_TX:              return "verzenden mislukt";
        case LED_STRIP_ERR_NOT_INITIALIZED: return "niet geinitialiseerd";
        default:                            return "?";
    }
}
