#include "core/panel_input.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

enum { IDLE = 0xFFFFU };

static PanelPinMap three_buttons(void) {
    PanelPinMap m = { .button_count = 3U, .mic_led_pin = { .index = 7U } };
    for (uint8_t i = 0U; i < 3U; ++i) {
        m.buttons[i] = (PanelButtonDef){ .pin = { .index = i }, .role = PANEL_BUTTON_ROLE_PERSON,
                                         .person_channel = i };
    }
    return m;
}

/* Port sample with the given buttons (bit i = button on pin i) held down */
static ExpanderPortBits down(uint16_t buttons) {
    return (ExpanderPortBits){ .bits = (uint16_t)(IDLE & (uint16_t)~buttons) };
}

int main(void) {
    PanelInput_Owned in;
    const PanelPinMap map = three_buttons();
    TEST_CHECK(PanelInput_init(&in, &map) == PANEL_MAP_OK);

    PanelButtonEvents ev = PanelInput_feed(&in, down(0U));
    TEST_CHECK(ev.pressed.bits == 0U && ev.released.bits == 0U && ev.held.bits == 0U);

    /* 1. Clean press: event on the 2nd sample (20..40 ms), exactly once */
    ev = PanelInput_feed(&in, down(0x1U));
    TEST_CHECK(ev.pressed.bits == 0U);
    ev = PanelInput_feed(&in, down(0x1U));
    TEST_CHECK(ev.pressed.bits == 0x1U && ev.held.bits == 0x1U);
    for (uint32_t k = 0U; k < 50U; ++k) {
        ev = PanelInput_feed(&in, down(0x1U));
        TEST_CHECK(ev.pressed.bits == 0U && ev.released.bits == 0U && ev.held.bits == 0x1U);
    }
    TEST_CHECK(PanelButtonMask_contains(PanelInput_held(&in), (PanelButtonIndex){ .index = 0U }));

    /* 2. Clean release: also after 2 samples, exactly once */
    ev = PanelInput_feed(&in, down(0U));
    TEST_CHECK(ev.released.bits == 0U && ev.held.bits == 0x1U);
    ev = PanelInput_feed(&in, down(0U));
    TEST_CHECK(ev.released.bits == 0x1U && ev.held.bits == 0U);

    /* 3. Single-sample glitches never produce an event */
    for (uint32_t k = 0U; k < 20U; ++k) {
        ev = PanelInput_feed(&in, down(0x2U)); /* glitch */
        TEST_CHECK(ev.pressed.bits == 0U);
        ev = PanelInput_feed(&in, down(0U));
        TEST_CHECK(ev.pressed.bits == 0U && ev.held.bits == 0U);
    }

    /* 4. Bouncing contact (press, bounce, press) -> exactly one press */
    static const uint16_t bounce[] = { 0x2U, 0x0U, 0x2U, 0x0U, 0x2U, 0x2U, 0x2U, 0x2U };
    uint32_t presses = 0U;
    for (uint32_t k = 0U; k < sizeof(bounce) / sizeof(bounce[0]); ++k) {
        ev = PanelInput_feed(&in, down(bounce[k]));
        presses += (ev.pressed.bits != 0U) ? 1U : 0U;
        TEST_CHECK(ev.released.bits == 0U);
    }
    TEST_CHECK(presses == 1U);
    TEST_CHECK(PanelInput_held(&in).bits == 0x2U);

    /* 5. Per-button debounce: a bouncing button 1 never delays button 2 */
    ev = PanelInput_feed(&in, down(0x2U | 0x4U));
    TEST_CHECK(ev.pressed.bits == 0U);
    ev = PanelInput_feed(&in, down(0x0U | 0x4U)); /* button 1 bounces open */
    TEST_CHECK(ev.pressed.bits == 0x4U);          /* button 2 still on time */
    TEST_CHECK(ev.held.bits == 0x6U);             /* button 1 still held (1 sample only) */
    ev = PanelInput_feed(&in, down(0x2U | 0x4U));
    TEST_CHECK(ev.pressed.bits == 0U && ev.released.bits == 0U && ev.held.bits == 0x6U);

    /* 6. Fail-safe: expander lost -> everything held is released at once */
    ev = PanelInput_feed_lost(&in);
    TEST_CHECK(ev.released.bits == 0x6U && ev.held.bits == 0U && ev.pressed.bits == 0U);
    ev = PanelInput_feed_lost(&in);
    TEST_CHECK(ev.released.bits == 0U); /* Only once */
    /* ...and a button still held when the expander comes back is a fresh press */
    ev = PanelInput_feed(&in, down(0x4U));
    TEST_CHECK(ev.pressed.bits == 0U);
    ev = PanelInput_feed(&in, down(0x4U));
    TEST_CHECK(ev.pressed.bits == 0x4U);

    /* 7. Output and spare pins never create events, even if LOW */
    PanelInput_Owned in2;
    TEST_CHECK(PanelInput_init(&in2, &map) == PANEL_MAP_OK);
    for (uint32_t k = 0U; k < 5U; ++k) {
        ev = PanelInput_feed(&in2, (ExpanderPortBits){ .bits = 0x0007U }); /* pins 3..15 LOW */
        TEST_CHECK(ev.pressed.bits == 0U && ev.held.bits == 0U);
    }

    /* 8. Invalid map: init refuses */
    PanelPinMap bad = map;
    bad.buttons[0].pin = (ExpanderPin){ .index = 15U }; /* GPB7 */
    TEST_CHECK(PanelInput_init(&in2, &bad) == PANEL_MAP_ERR_BUTTON_ON_OUTPUT_ONLY_PIN);
    TEST_CHECK(!in2.is_initialized);

    (void)printf("test_panel_input: all checks passed\n");
    return 0;
}
