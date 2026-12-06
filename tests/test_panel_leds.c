#include "core/panel_leds.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static bool rgb_eq(RgbColor a, RgbColor b) {
    return (a.r == b.r) && (a.g == b.g) && (a.b == b.b);
}

/* Chain: LED 0 = network, LEDs 1..5 = person 0..4, LED 6 = spare */
static PanelLedLayout layout_7(void) {
    PanelLedLayout l = { .count = 7U };
    l.leds[0] = (PanelLedDef){ .role = PANEL_LED_ROLE_NETWORK };
    for (uint8_t i = 0U; i < 5U; ++i) {
        l.leds[1U + i] = (PanelLedDef){ .role = PANEL_LED_ROLE_PERSON, .person_channel = i };
    }
    l.leds[6] = (PanelLedDef){ .role = PANEL_LED_ROLE_UNUSED };
    return l;
}

int main(void) {
    const PanelLedLayout  layout  = layout_7();
    const PanelPalette    palette = PanelPalette_default();
    const LedCurrentModel model   = { .per_channel_full = { .ua = 20000U }, .quiescent_per_led = { .ua = 700U } };
    const RgbColor        black   = { 0U, 0U, 0U };
    LedFrame_Owned        f;

    TEST_CHECK(PanelLedLayout_is_valid(&layout));

    PanelLedRenderParams p = {
        .layout = &layout, .palette = &palette, .current = &model,
        .status = { .online = { .bits = 0x05U }, .talking = { .bits = 0x04U }, .network_up = true },
        .brightness = { .level = 255U }, .budget = { .ua = 1000000U }
    };

    /* 1. Truth table at full brightness, unlimited budget */
    PanelLeds_render(&f, p);
    TEST_CHECK(f.count == 7U);
    TEST_CHECK(rgb_eq(f.px[0], palette.network_up));
    TEST_CHECK(rgb_eq(f.px[1], palette.person_online));  /* ch0 online */
    TEST_CHECK(rgb_eq(f.px[2], black));                  /* ch1 offline */
    TEST_CHECK(rgb_eq(f.px[3], palette.person_talking)); /* ch2 online + talking: talking wins */
    TEST_CHECK(rgb_eq(f.px[4], black));
    TEST_CHECK(rgb_eq(f.px[5], black));
    TEST_CHECK(rgb_eq(f.px[6], black));                  /* spare always off */

    p.status.network_up = false;
    p.status.talking    = (PanelChannelMask){ .bits = 0x10U }; /* talking but not (yet) online */
    PanelLeds_render(&f, p);
    TEST_CHECK(rgb_eq(f.px[0], black));
    TEST_CHECK(rgb_eq(f.px[5], palette.person_talking));

    /* 2. Lamp test: every LED (also spare) shows the lamp-test colour */
    p.status.lamp_test = true;
    PanelLeds_render(&f, p);
    for (uint8_t i = 0U; i < f.count; ++i) {
        TEST_CHECK(rgb_eq(f.px[i], palette.lamp_test));
    }
    p.status.lamp_test = false;

    /* 3. Brightness scales every channel, never above the request */
    p.status = (PanelLedStatus){ .online = { .bits = 0x1FU }, .network_up = true };
    p.brightness = (LedBrightness){ .level = 64U };
    PanelLeds_render(&f, p);
    TEST_CHECK(f.px[1].g == 64U && f.px[1].r == 0U && f.px[1].b == 0U);
    TEST_CHECK(f.px[0].b == 64U);
    p.brightness = (LedBrightness){ .level = 0U };
    PanelLeds_render(&f, p);
    for (uint8_t i = 0U; i < f.count; ++i) {
        TEST_CHECK(rgb_eq(f.px[i], black));
    }

    /* 4. Current model: dark chain = quiescent only; full white 7 LEDs = 7*3*20 mA + 7*0.7 mA */
    TEST_CHECK(LedFrame_estimate_current(&f, &model).ua == 7U * 700U);
    p.status.lamp_test = true;
    p.brightness = (LedBrightness){ .level = 255U };
    PanelLeds_render(&f, p);
    TEST_CHECK(LedFrame_estimate_current(&f, &model).ua == (7U * 3U * 20000U) + (7U * 700U));

    /* 5. Budget cap: lamp test on USB (e.g. 100 mA) is scaled down, hue kept, fits */
    p.budget = (CurrentUa){ .ua = 100000U };
    PanelLeds_render(&f, p);
    TEST_CHECK(LedFrame_estimate_current(&f, &model).ua <= 100000U);
    TEST_CHECK(f.px[0].r > 0U && f.px[0].r == f.px[0].g && f.px[0].g == f.px[0].b); /* still white */
    TEST_CHECK(f.px[0].r < 255U);

    /* 6. Cap property over many budgets and states (incl. budget below dark current) */
    for (uint32_t budget = 0U; budget <= 500000U; budget += 777U) {
        for (uint16_t online = 0U; online < 32U; online = (uint16_t)(online + 7U)) {
            p.status = (PanelLedStatus){ .online = { .bits = online }, .talking = { .bits = (uint16_t)(online >> 1) },
                                         .network_up = (online & 1U) != 0U };
            p.budget = (CurrentUa){ .ua = budget };
            PanelLeds_render(&f, p);
            const uint32_t est = LedFrame_estimate_current(&f, &model).ua;
            if (budget >= 7U * 700U) {
                TEST_CHECK(est <= budget);
            } else {
                TEST_CHECK(est == 7U * 700U); /* Fully dark: nothing more we can do */
            }
        }
    }

    /* 7. GRB wire order, MSB-first is the platform's job: bytes are G, R, B */
    LedFrame_Owned two = { .count = 2U };
    two.px[0] = (RgbColor){ .r = 0x11U, .g = 0x22U, .b = 0x33U };
    two.px[1] = (RgbColor){ .r = 0xAAU, .g = 0xBBU, .b = 0xCCU };
    uint8_t buf[UHURA_PANEL_MAX_LEDS * UHURA_WS2812_BYTES_PER_LED];
    const ByteSlice_Loaned bytes = LedFrame_encode_grb(&two, (ByteSliceMut_Loaned){
        .data = buf, .len = 0U, .capacity = sizeof(buf) });
    TEST_CHECK(bytes.len == 6U);
    TEST_CHECK(bytes.data[0] == 0x22U && bytes.data[1] == 0x11U && bytes.data[2] == 0x33U);
    TEST_CHECK(bytes.data[3] == 0xBBU && bytes.data[4] == 0xAAU && bytes.data[5] == 0xCCU);

    /* Too small buffer: nothing written, len 0 */
    const ByteSlice_Loaned none = LedFrame_encode_grb(&two, (ByteSliceMut_Loaned){
        .data = buf, .len = 0U, .capacity = 5U });
    TEST_CHECK(none.len == 0U);

    /* 7b. Messages phase 1: unanswered pulses purple; talking > unanswered > online */
    p.budget     = (CurrentUa){ .ua = 1000000U };
    p.brightness = (LedBrightness){ .level = 255U };
    p.status = (PanelLedStatus){
        .online = { .bits = 0x1FU }, .talking = { .bits = 0x01U }, .unanswered = { .bits = 0x03U },
        .pulse_level = { .level = 255U }
    };
    PanelLeds_render(&f, p);
    TEST_CHECK(rgb_eq(f.px[1], palette.person_talking));     /* ch0: talking wins */
    TEST_CHECK(rgb_eq(f.px[2], palette.person_unanswered));  /* ch1: unanswered over online */
    TEST_CHECK(rgb_eq(f.px[3], palette.person_online));      /* ch2: online */
    p.status.pulse_level = (LedBrightness){ .level = 128U };
    PanelLeds_render(&f, p);
    TEST_CHECK(f.px[2].b == (uint8_t)((255U * 128U) / 255U) && f.px[2].g == 0U);

    /* Pulse: 1 s period, never dark, 10 steps per second, symmetric */
    uint8_t lo = 255U, hi = 0U;
    for (uint64_t t_ms = 0U; t_ms < 3000U; t_ms += 10U) {
        const uint8_t lv = PanelLeds_pulse_level((MonotonicTimeUs){ .us = t_ms * 1000U }).level;
        lo = (lv < lo) ? lv : lo;
        hi = (lv > hi) ? lv : hi;
        TEST_CHECK(lv == PanelLeds_pulse_level((MonotonicTimeUs){ .us = (t_ms + 1000U) * 1000U }).level);
        TEST_CHECK(lv == PanelLeds_pulse_level((MonotonicTimeUs){ .us = ((t_ms / 100U) * 100U) * 1000U }).level);
    }
    TEST_CHECK(lo == (uint8_t)UHURA_PULSE_MIN_LEVEL && hi == 255U);
    TEST_CHECK(PanelLeds_pulse_level((MonotonicTimeUs){ .us = 200000U }).level ==
               PanelLeds_pulse_level((MonotonicTimeUs){ .us = 800000U }).level);

    /* 8. Layout validation */
    PanelLedLayout bad = layout;
    bad.leds[2].person_channel = UHURA_PANEL_MAX_CHANNELS;
    TEST_CHECK(!PanelLedLayout_is_valid(&bad));
    bad = layout;
    bad.count = UHURA_PANEL_MAX_LEDS + 1U;
    TEST_CHECK(!PanelLedLayout_is_valid(&bad));

    (void)printf("test_panel_leds: all checks passed\n");
    return 0;
}
