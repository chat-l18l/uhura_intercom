#include "core/panel_map.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

enum { GPA0 = 0U, GPA5 = 5U, GPA7 = 7U, GPB0 = 8U, GPB7 = 15U };

/* Louder bring-up panel: 5 people on GPA0..GPA4, All-Call on GPA5, red LED on GPA7 */
static PanelPinMap louder_map(void) {
    PanelPinMap m = { .button_count = 6U, .mic_led_pin = { .index = GPA7 } };
    for (uint8_t i = 0U; i < 5U; ++i) {
        m.buttons[i] = (PanelButtonDef){ .pin = { .index = (uint8_t)(GPA0 + i) },
                                         .role = PANEL_BUTTON_ROLE_PERSON, .person_channel = i };
    }
    m.buttons[5] = (PanelButtonDef){ .pin = { .index = GPA5 }, .role = PANEL_BUTTON_ROLE_ALL_CALL };
    return m;
}

int main(void) {
    /* 1. The bring-up map is valid and gives the expected register images */
    PanelPinMap m = louder_map();
    TEST_CHECK(PanelPinMap_validate(&m) == PANEL_MAP_OK);

    const PanelRegisterImage img = PanelPinMap_register_image(&m);
    TEST_CHECK(img.iodir.bits == 0x7F7FU);      /* Outputs: GPA7 (LED) and GPB7 only */
    TEST_CHECK(img.gppu.bits == img.iodir.bits); /* Pull-up on every input, spare pins too */
    TEST_CHECK(img.olat_idle.bits == 0xFFFFU);  /* LED off at init (active LOW) */

    /* 2. MIC LED latch: only its own pin goes LOW */
    TEST_CHECK(PanelPinMap_output_latch(&m, (PanelOutputState){ .mic_on = false }).bits == 0xFFFFU);
    TEST_CHECK(PanelPinMap_output_latch(&m, (PanelOutputState){ .mic_on = true }).bits == 0xFF7FU);

    /* 3. LED on another pin: GPA7 and GPB7 still outputs, that pin too */
    PanelPinMap m2 = m;
    m2.mic_led_pin = (ExpanderPin){ .index = GPB0 };
    TEST_CHECK(PanelPinMap_validate(&m2) == PANEL_MAP_OK);
    TEST_CHECK(PanelPinMap_register_image(&m2).iodir.bits == 0x7E7FU);

    /* 4. Active-LOW decoding; output pins never read as buttons */
    TEST_CHECK(PanelPinMap_pressed_from_port(&m, (ExpanderPortBits){ .bits = 0xFFFFU }).bits == 0U);
    TEST_CHECK(PanelPinMap_pressed_from_port(&m, (ExpanderPortBits){ .bits = 0xFFFEU }).bits == 0x01U);
    TEST_CHECK(PanelPinMap_pressed_from_port(&m, (ExpanderPortBits){ .bits = 0xFFDBU }).bits == 0x24U);
    TEST_CHECK(PanelPinMap_pressed_from_port(&m, (ExpanderPortBits){ .bits = 0x0000U }).bits == 0x3FU);

    /* 5. Rejected maps */
    PanelPinMap bad = m2;
    bad.buttons[0].pin = (ExpanderPin){ .index = GPB0 };
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_DUPLICATE_PIN); /* = LED pin */
    bad = m2;
    bad.buttons[0].pin = (ExpanderPin){ .index = GPA7 };
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_BUTTON_ON_OUTPUT_ONLY_PIN);
    bad = m;
    bad.buttons[2].pin = (ExpanderPin){ .index = GPB7 };
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_BUTTON_ON_OUTPUT_ONLY_PIN);
    bad = m;
    bad.buttons[3].pin = (ExpanderPin){ .index = GPA0 };
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_DUPLICATE_PIN);
    bad = m;
    bad.buttons[1].pin = (ExpanderPin){ .index = 16U };
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_PIN_OUT_OF_RANGE);
    bad = m;
    bad.mic_led_pin = (ExpanderPin){ .index = 16U };
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_PIN_OUT_OF_RANGE);
    bad = m;
    bad.button_count = UHURA_PANEL_MAX_BUTTONS + 1U;
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_TOO_MANY_BUTTONS);
    bad = m;
    bad.buttons[4].person_channel = UHURA_PANEL_MAX_BUTTONS;
    TEST_CHECK(PanelPinMap_validate(&bad) == PANEL_MAP_ERR_BAD_PERSON_CHANNEL);

    /* 6. The maximum: 14 buttons on every pin except GPA7/GPB7, LED elsewhere is impossible
     *    (all 14 input-capable pins used) -> LED must sit on GPA7 or GPB7 */
    PanelPinMap full = { .button_count = UHURA_PANEL_MAX_BUTTONS, .mic_led_pin = { .index = GPA7 } };
    uint8_t n = 0U;
    for (uint8_t pin = 0U; pin < UHURA_EXPANDER_PIN_COUNT; ++pin) {
        if ((pin == GPA7) || (pin == GPB7)) {
            continue;
        }
        full.buttons[n] = (PanelButtonDef){ .pin = { .index = pin }, .role = PANEL_BUTTON_ROLE_PERSON,
                                            .person_channel = n };
        ++n;
    }
    TEST_CHECK(n == UHURA_PANEL_MAX_BUTTONS);
    TEST_CHECK(PanelPinMap_validate(&full) == PANEL_MAP_OK);
    TEST_CHECK(PanelPinMap_register_image(&full).iodir.bits == 0x7F7FU);
    TEST_CHECK(PanelPinMap_pressed_from_port(&full, (ExpanderPortBits){ .bits = 0U }).bits == 0x3FFFU);

    (void)printf("test_panel_map: all checks passed\n");
    return 0;
}
