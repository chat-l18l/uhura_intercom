#ifndef UHURA_PLATFORM_ESP32_LED_STRIP_H
#define UHURA_PLATFORM_ESP32_LED_STRIP_H

#include "core/panel_leds.h"
#include "platform/esp32/board_profile.h"

/* =========================================================================
 * WS2812B Chain on one RMT TX channel (Step B5b)
 *
 * Datasheet: docs/datasheets/worldsemi_ws2812b_datasheet.pdf
 *   T0H 0.40 us, T0L 0.85 us, T1H 0.80 us, T1L 0.45 us (each +-150 ns),
 *   GRB, MSB first, reset (low) > 50 us. We hold >= 300 us between frames,
 *   which also covers newer WS2812B variants.
 *
 * At 20 MHz RMT resolution (50 ns ticks) all four times are exact:
 *   T0H 8, T0L 17, T1H 16, T1L 9 ticks.
 *
 * The channel gets enough RMT memory for the WHOLE frame (<= 21 LEDs =
 * 504 symbols of 512), so no refill interrupt is needed mid-frame and a
 * flash write (NVS) can never stretch a bit (AGENTS invariant #3).
 * The colour logic lives in core/panel_leds.c; this file only clocks bytes.
 * ========================================================================= */

enum {
    LED_STRIP_RMT_RESOLUTION_HZ = 20000000U,
    LED_STRIP_T0H_TICKS         = 8U,   /* 0.40 us */
    LED_STRIP_T0L_TICKS         = 17U,  /* 0.85 us */
    LED_STRIP_T1H_TICKS         = 16U,  /* 0.80 us */
    LED_STRIP_T1L_TICKS         = 9U,   /* 0.45 us */
    LED_STRIP_RESET_US          = 300U, /* > 50 us (datasheet), margin for newer variants */
    LED_STRIP_RMT_BLOCK_SYMBOLS = 64U,  /* ESP32: one RMT memory block */
    LED_STRIP_TX_TIMEOUT_MS     = 20U
};

static_assert((LED_STRIP_T0H_TICKS * 1000000000ULL) / LED_STRIP_RMT_RESOLUTION_HZ == 400U, "T0H 0.40 us");
static_assert((LED_STRIP_T0L_TICKS * 1000000000ULL) / LED_STRIP_RMT_RESOLUTION_HZ == 850U, "T0L 0.85 us");
static_assert((LED_STRIP_T1H_TICKS * 1000000000ULL) / LED_STRIP_RMT_RESOLUTION_HZ == 800U, "T1H 0.80 us");
static_assert((LED_STRIP_T1L_TICKS * 1000000000ULL) / LED_STRIP_RMT_RESOLUTION_HZ == 450U, "T1L 0.45 us");

typedef enum {
    LED_STRIP_OK = 0,
    LED_STRIP_ERR_ABSENT,        /* Board has no LED chain */
    LED_STRIP_ERR_BAD_LAYOUT,
    LED_STRIP_ERR_RMT,           /* Channel / encoder setup failed */
    LED_STRIP_ERR_TX,            /* Transmit or wait-done failed */
    LED_STRIP_ERR_NOT_INITIALIZED
} LedStripError;

typedef struct {
    void          *rmt_channel;    /* Opaque rmt_channel_handle_t */
    void          *rmt_encoder;    /* Opaque rmt_encoder_handle_t */
    uint8_t        grb[UHURA_PANEL_MAX_LEDS * UHURA_WS2812_BYTES_PER_LED]; /* Stays valid during TX */
    uint8_t        led_count;
    int64_t        last_tx_end_us; /* For the >= 300 us reset gap */
    uint32_t       frames_sent;
    uint32_t       tx_errors;
    bool           is_initialized;
} LedStrip_Owned;

NODISCARD LedStripError LedStrip_init(LedStrip_Owned *ctx, const BoardDescriptor *board);

/* Sends one frame (blocks until done, about 30 us per LED + reset gap) */
NODISCARD LedStripError LedStrip_show(LedStrip_Owned *ctx, const LedFrame_Owned *frame);

NODISCARD const char *LedStripError_name(LedStripError err);

#endif /* UHURA_PLATFORM_ESP32_LED_STRIP_H */
