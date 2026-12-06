#include "core/panel_leds.h"

#include <string.h>

static_assert(UHURA_PANEL_MAX_CHANNELS <= 16U, "PanelChannelMask holds 16 bits");
static_assert(UHURA_PANEL_MAX_LEDS <= 255U, "LED count must fit uint8_t");

static const RgbColor k_black = { .r = 0U, .g = 0U, .b = 0U };

NODISCARD static uint32_t channel_sum(const LedFrame_Owned *frame);
NODISCARD static RgbColor scale_rgb(RgbColor c, uint32_t num, uint32_t den);

NODISCARD bool PanelLedLayout_is_valid(const PanelLedLayout *layout) {
    assert(layout != NULL);
    if (layout->count > UHURA_PANEL_MAX_LEDS) {
        return false;
    }
    for (uint8_t i = 0U; i < layout->count; ++i) {
        const PanelLedDef *d = &layout->leds[i];
        if ((d->role == PANEL_LED_ROLE_PERSON) && (d->person_channel >= UHURA_PANEL_MAX_CHANNELS)) {
            return false;
        }
        if ((d->role != PANEL_LED_ROLE_UNUSED) && (d->role != PANEL_LED_ROLE_PERSON) &&
            (d->role != PANEL_LED_ROLE_NETWORK)) {
            return false;
        }
    }
    return true;
}

NODISCARD PanelPalette PanelPalette_default(void) {
    return (PanelPalette){
        .person_online  = { .r = 0U,   .g = 255U, .b = 0U   },
        .person_talking = { .r = 255U, .g = 170U, .b = 0U   },
        .person_unanswered = { .r = 170U, .g = 0U, .b = 255U },
        .network_up     = { .r = 0U,   .g = 0U,   .b = 255U },
        .lamp_test      = { .r = 255U, .g = 255U, .b = 255U }
    };
}

NODISCARD static bool channel_set(PanelChannelMask mask, uint8_t channel) {
    assert(channel < UHURA_PANEL_MAX_CHANNELS);
    return (mask.bits & (1U << channel)) != 0U;
}

NODISCARD static RgbColor led_colour(const PanelLedDef *d, const PanelLedRenderParams *p) {
    if (p->status.lamp_test) {
        return p->palette->lamp_test;
    }
    switch (d->role) {
        case PANEL_LED_ROLE_PERSON:
            if (channel_set(p->status.talking, d->person_channel)) {
                return p->palette->person_talking; /* Talking wins over everything */
            }
            if (channel_set(p->status.unanswered, d->person_channel)) {
                return scale_rgb(p->palette->person_unanswered, p->status.pulse_level.level, 255U);
            }
            if (channel_set(p->status.online, d->person_channel)) {
                return p->palette->person_online;
            }
            return k_black;
        case PANEL_LED_ROLE_NETWORK:
            return p->status.network_up ? p->palette->network_up : k_black;
        case PANEL_LED_ROLE_UNUSED:
        default:
            return k_black;
    }
}

/* c * num / den, rounded down (never brighter than requested) */
NODISCARD static uint8_t scale_u8(uint8_t c, uint32_t num, uint32_t den) {
    assert(den > 0U);
    assert(num <= den);
    return (uint8_t)(((uint64_t)c * num) / den);
}

NODISCARD static RgbColor scale_rgb(RgbColor c, uint32_t num, uint32_t den) {
    return (RgbColor){ .r = scale_u8(c.r, num, den), .g = scale_u8(c.g, num, den), .b = scale_u8(c.b, num, den) };
}

void PanelLeds_render(LedFrame_Owned *out, PanelLedRenderParams params) {
    assert(out != NULL);
    assert(params.layout != NULL);
    assert(params.palette != NULL);
    assert(params.current != NULL);
    assert(PanelLedLayout_is_valid(params.layout));

    memset(out, 0, sizeof(*out));
    out->count = params.layout->count;
    for (uint8_t i = 0U; i < out->count; ++i) {
        const RgbColor c = led_colour(&params.layout->leds[i], &params);
        out->px[i] = scale_rgb(c, params.brightness.level, 255U);
    }
    LedFrame_limit_current(out, params.current, params.budget);

    /* Post: within budget, or (budget below the dark-chain current) fully dark */
    assert((LedFrame_estimate_current(out, params.current).ua <= params.budget.ua) ||
           (channel_sum(out) == 0U));
}

NODISCARD static uint32_t channel_sum(const LedFrame_Owned *frame) {
    uint32_t sum = 0U;
    for (uint8_t i = 0U; i < frame->count; ++i) {
        sum += (uint32_t)frame->px[i].r + (uint32_t)frame->px[i].g + (uint32_t)frame->px[i].b;
    }
    return sum; /* <= 21 * 3 * 255 = 16065 */
}

NODISCARD static uint32_t quiescent_total(const LedFrame_Owned *frame, const LedCurrentModel *model) {
    return (uint32_t)frame->count * model->quiescent_per_led.ua;
}

NODISCARD CurrentUa LedFrame_estimate_current(const LedFrame_Owned *frame, const LedCurrentModel *model) {
    assert(frame != NULL);
    assert(model != NULL);
    assert(frame->count <= UHURA_PANEL_MAX_LEDS);

    /* Round up so the estimate never under-reports */
    const uint64_t active = ((uint64_t)channel_sum(frame) * model->per_channel_full.ua + 254U) / 255U;
    const uint64_t total  = active + quiescent_total(frame, model);
    assert(total <= UINT32_MAX);
    return (CurrentUa){ .ua = (uint32_t)total };
}

void LedFrame_limit_current(LedFrame_Owned *frame, const LedCurrentModel *model, CurrentUa budget) {
    assert(frame != NULL);
    assert(model != NULL);
    assert(frame->count <= UHURA_PANEL_MAX_LEDS);

    const uint32_t estimate = LedFrame_estimate_current(frame, model).ua;
    if ((estimate <= budget.ua) || (channel_sum(frame) == 0U)) {
        return; /* Fits, or already dark (budget below the dark-chain current) */
    }
    const uint32_t quiescent = quiescent_total(frame, model);
    const uint32_t active    = estimate - quiescent; /* > 0 here */
    const uint32_t allowed   = (budget.ua > quiescent) ? (budget.ua - quiescent) : 0U;

    /* One step is always enough. With S = channel sum and I = per-channel current:
     *   active >= S*I/255 (rounded up), and flooring gives S' <= S*allowed/active,
     *   so S'*I/255 <= allowed; allowed is an integer, so ceil(S'*I/255) <= allowed. */
    for (uint8_t i = 0U; i < frame->count; ++i) {
        frame->px[i] = scale_rgb(frame->px[i], allowed, active);
    }
    assert(LedFrame_estimate_current(frame, model).ua <= quiescent + allowed);
}

NODISCARD ByteSlice_Loaned LedFrame_encode_grb(const LedFrame_Owned *frame, ByteSliceMut_Loaned out) {
    assert(frame != NULL);
    assert(out.data != NULL);
    assert(frame->count <= UHURA_PANEL_MAX_LEDS);

    const size_t need = (size_t)frame->count * UHURA_WS2812_BYTES_PER_LED;
    if (out.capacity < need) {
        return (ByteSlice_Loaned){ .data = out.data, .len = 0U };
    }
    for (uint8_t i = 0U; i < frame->count; ++i) {
        const size_t o = (size_t)i * UHURA_WS2812_BYTES_PER_LED;
        out.data[o + 0U] = frame->px[i].g; /* WS2812B: G7..G0 first */
        out.data[o + 1U] = frame->px[i].r;
        out.data[o + 2U] = frame->px[i].b;
    }
    return (ByteSlice_Loaned){ .data = out.data, .len = need };
}

NODISCARD LedBrightness PanelLeds_pulse_level(MonotonicTimeUs now) {
    const uint64_t step_ms  = 1000U / (uint64_t)UHURA_PULSE_STEPS_PER_S;        /* 100 ms */
    const uint64_t t_ms     = ((now.us / 1000U) / step_ms) * step_ms;             /* quantised */
    const uint64_t phase    = t_ms % (uint64_t)UHURA_PULSE_PERIOD_MS;             /* 0..999 */
    const uint64_t half     = (uint64_t)UHURA_PULSE_PERIOD_MS / 2U;
    const uint64_t tri      = (phase < half) ? phase : ((uint64_t)UHURA_PULSE_PERIOD_MS - phase); /* 0..500 */
    const uint64_t span     = 255U - (uint64_t)UHURA_PULSE_MIN_LEVEL;
    const uint64_t level    = (uint64_t)UHURA_PULSE_MIN_LEVEL + ((tri * span) / half);
    assert(level <= 255U);
    return (LedBrightness){ .level = (uint8_t)level };
}
