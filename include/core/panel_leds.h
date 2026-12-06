#ifndef UHURA_CORE_PANEL_LEDS_H
#define UHURA_CORE_PANEL_LEDS_H

#include "core/types.h"

/* =========================================================================
 * Addressable Panel LEDs (WS2812B chain): state -> colours -> GRB bytes
 * Pure, host-tested. The platform only clocks the bytes out (ESP32 RMT).
 *
 * Datasheet: docs/datasheets/worldsemi_ws2812b_datasheet.pdf
 *   - 24 bits per LED, order G7..G0 R7..R0 B7..B0, MSB first ("GRB").
 *
 * "One lamp = one meaning" (REQUIREMENTS 1.3):
 *   - person LED: off = not reachable, ONLINE colour = reachable,
 *     TALKING colour = this person is talking to you now,
 *     UNANSWERED colour, PULSING = this person sought contact and waits for an
 *     answer (messages phase 1). Priority: talking > unanswered > online.
 *     Pulsing is the ONE blinking meaning ("someone waits for you"), not a code.
 *   - network LED: NETWORK colour when Wi-Fi + discovery are up, else off.
 *   - The red MIC-ON lamp is NOT here: it is a plain LED (see panel_map.h).
 *
 * Current: the WS2812B datasheet gives no LED current. The per-channel
 * current is therefore a board parameter (measured in step B5b) and every
 * rendered frame is scaled down until its estimate fits the budget
 * (low on USB power, like the amplifier volume ceiling).
 * ========================================================================= */

enum {
    UHURA_PANEL_MAX_LEDS       = 21U,  /* 21 x 24 = 504 <= 512 ESP32 RMT symbols: */
    UHURA_WS2812_BITS_PER_LED  = 24U,  /* the whole frame fits in RMT RAM, so a */
    UHURA_ESP32_RMT_SYMBOLS    = 512U, /* flash write can never stall a refill */
    UHURA_WS2812_BYTES_PER_LED = 3U,
    UHURA_PANEL_MAX_CHANNELS   = 14U,  /* Person channels (one per possible button) */
    UHURA_PULSE_PERIOD_MS      = 1000U,/* One slow "breath" per second */
    UHURA_PULSE_STEPS_PER_S    = 10U,  /* Quantised: at most 10 LED frames per second */
    UHURA_PULSE_MIN_LEVEL      = 38U   /* ~15 % of full: never fully dark while pulsing */
};

static_assert(UHURA_PANEL_MAX_LEDS * UHURA_WS2812_BITS_PER_LED <= UHURA_ESP32_RMT_SYMBOLS,
              "Whole LED frame must fit in the ESP32 RMT symbol memory");

typedef struct { uint8_t r; uint8_t g; uint8_t b; } RgbColor;
typedef struct { uint8_t  level; } LedBrightness;    /* Global scale 0..255 (255 = full) */
typedef struct { uint32_t ua;    } CurrentUa;        /* Microampere */
typedef struct { uint16_t bits;  } PanelChannelMask; /* Bit n = person channel n */

typedef enum {
    PANEL_LED_ROLE_UNUSED  = 0, /* Always off (spare LED in the chain) */
    PANEL_LED_ROLE_PERSON  = 1,
    PANEL_LED_ROLE_NETWORK = 2
} PanelLedRole;

typedef struct {
    PanelLedRole role;
    uint8_t      person_channel; /* PERSON only: 0..UHURA_PANEL_MAX_CHANNELS-1 */
} PanelLedDef;

typedef struct {
    PanelLedDef leds[UHURA_PANEL_MAX_LEDS]; /* Index = position in the WS2812 chain */
    uint8_t     count;
} PanelLedLayout;

typedef struct {
    RgbColor person_online;
    RgbColor person_talking;
    RgbColor person_unanswered;
    RgbColor network_up;
    RgbColor lamp_test;
} PanelPalette;

typedef struct {
    CurrentUa per_channel_full;  /* One colour channel at value 255 */
    CurrentUa quiescent_per_led; /* Drawn even when the LED is dark */
} LedCurrentModel;

typedef struct {
    PanelChannelMask online;
    PanelChannelMask talking;
    PanelChannelMask unanswered; /* Messages phase 1: pulses with pulse_level */
    LedBrightness    pulse_level;/* From PanelLeds_pulse_level(now) */
    bool             network_up;
    bool             lamp_test;  /* Boot lamp test: every LED lamp_test colour */
} PanelLedStatus;

typedef struct {
    RgbColor px[UHURA_PANEL_MAX_LEDS];
    uint8_t  count;
} LedFrame_Owned;

typedef struct {
    const PanelLedLayout  *layout;
    const PanelPalette    *palette;
    const LedCurrentModel *current;
    PanelLedStatus         status;
    LedBrightness          brightness;
    CurrentUa              budget;   /* Total chain budget incl. quiescent current */
} PanelLedRenderParams;

NODISCARD bool PanelLedLayout_is_valid(const PanelLedLayout *layout);

/* Default palette: online green, talking yellow, unanswered purple,
 * network blue, lamp test white */
NODISCARD PanelPalette PanelPalette_default(void);

/* State -> colours -> brightness -> current cap. Post: estimate <= budget. */
void PanelLeds_render(LedFrame_Owned *out, PanelLedRenderParams params);

/* Triangle "breath" 1 s period between UHURA_PULSE_MIN_LEVEL and 255,
 * quantised to 10 steps per second (pure function of monotonic time) */
NODISCARD LedBrightness PanelLeds_pulse_level(MonotonicTimeUs now);

NODISCARD CurrentUa LedFrame_estimate_current(const LedFrame_Owned *frame, const LedCurrentModel *model);

/* Scales the whole frame down (same factor for every channel, so colours keep
 * their hue) until the estimate fits the budget. No-op if it already fits. */
void LedFrame_limit_current(LedFrame_Owned *frame, const LedCurrentModel *model, CurrentUa budget);

/* Serialises the frame as WS2812 GRB bytes into out (capacity >= count * 3).
 * Returns the written bytes; len == 0 if the capacity is too small. */
NODISCARD ByteSlice_Loaned LedFrame_encode_grb(const LedFrame_Owned *frame, ByteSliceMut_Loaned out);

#endif /* UHURA_CORE_PANEL_LEDS_H */
