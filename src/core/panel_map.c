#include "core/panel_map.h"

static_assert(UHURA_PANEL_MAX_BUTTONS == UHURA_EXPANDER_PIN_COUNT - 2U,
              "Two MCP23017 pins (GPA7, GPB7) are output only");
static_assert(UHURA_PANEL_MAX_BUTTONS <= 16U, "PanelButtonMask holds 16 bits");
static_assert(UHURA_EXPANDER_PIN_COUNT == 16U, "ExpanderPortBits holds 16 bits");

NODISCARD static uint16_t pin_bit(ExpanderPin pin) {
    assert(pin.index < UHURA_EXPANDER_PIN_COUNT);
    return (uint16_t)(1U << pin.index);
}

NODISCARD PanelMapError PanelPinMap_validate(const PanelPinMap *map) {
    assert(map != NULL);

    if (map->button_count > UHURA_PANEL_MAX_BUTTONS) {
        return PANEL_MAP_ERR_TOO_MANY_BUTTONS;
    }
    if (map->mic_led_pin.index >= UHURA_EXPANDER_PIN_COUNT) {
        return PANEL_MAP_ERR_PIN_OUT_OF_RANGE;
    }

    uint16_t used = pin_bit(map->mic_led_pin);
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        const PanelButtonDef *b = &map->buttons[i];
        if (b->pin.index >= UHURA_EXPANDER_PIN_COUNT) {
            return PANEL_MAP_ERR_PIN_OUT_OF_RANGE;
        }
        if ((b->pin.index == UHURA_EXPANDER_GPA7) || (b->pin.index == UHURA_EXPANDER_GPB7)) {
            return PANEL_MAP_ERR_BUTTON_ON_OUTPUT_ONLY_PIN;
        }
        if ((used & pin_bit(b->pin)) != 0U) {
            return PANEL_MAP_ERR_DUPLICATE_PIN;
        }
        if ((b->role != PANEL_BUTTON_ROLE_PERSON) && (b->role != PANEL_BUTTON_ROLE_ALL_CALL) &&
            (b->role != PANEL_BUTTON_ROLE_MESSAGES)) {
            return PANEL_MAP_ERR_BAD_PERSON_CHANNEL;
        }
        if ((b->role == PANEL_BUTTON_ROLE_PERSON) && (b->person_channel >= UHURA_PANEL_MAX_BUTTONS)) {
            return PANEL_MAP_ERR_BAD_PERSON_CHANNEL;
        }
        used = (uint16_t)(used | pin_bit(b->pin));
    }
    return PANEL_MAP_OK;
}

NODISCARD PanelRegisterImage PanelPinMap_register_image(const PanelPinMap *map) {
    assert(map != NULL);
    assert(PanelPinMap_validate(map) == PANEL_MAP_OK);

    const uint16_t outputs = (uint16_t)((1U << UHURA_EXPANDER_GPA7) | (1U << UHURA_EXPANDER_GPB7) |
                                        pin_bit(map->mic_led_pin));
    const uint16_t inputs  = (uint16_t)~outputs;
    const PanelRegisterImage img = {
        .iodir     = { .bits = inputs },
        .gppu      = { .bits = inputs },
        .olat_idle = { .bits = 0xFFFFU }
    };
    /* Post: output-only pins are never inputs, the MIC LED pin is an output */
    assert((img.iodir.bits & (1U << UHURA_EXPANDER_GPA7)) == 0U);
    assert((img.iodir.bits & (1U << UHURA_EXPANDER_GPB7)) == 0U);
    assert((img.iodir.bits & pin_bit(map->mic_led_pin)) == 0U);
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        assert((img.iodir.bits & pin_bit(map->buttons[i].pin)) != 0U); /* Every button is an input */
    }
    return img;
}

NODISCARD ExpanderPortBits PanelPinMap_output_latch(const PanelPinMap *map, PanelOutputState state) {
    assert(map != NULL);
    uint16_t olat = 0xFFFFU;
    if (state.mic_on) {
        olat = (uint16_t)(olat & (uint16_t)~pin_bit(map->mic_led_pin));
    }
    return (ExpanderPortBits){ .bits = olat };
}

NODISCARD PanelButtonMask PanelPinMap_pressed_from_port(const PanelPinMap *map, ExpanderPortBits raw) {
    assert(map != NULL);
    assert(map->button_count <= UHURA_PANEL_MAX_BUTTONS);
    uint16_t pressed = 0U;
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        if ((raw.bits & pin_bit(map->buttons[i].pin)) == 0U) { /* Active LOW */
            pressed = (uint16_t)(pressed | (1U << i));
        }
    }
    return (PanelButtonMask){ .bits = pressed };
}

NODISCARD const char *PanelMapError_name(PanelMapError err) {
    switch (err) {
        case PANEL_MAP_OK:                            return "ok";
        case PANEL_MAP_ERR_TOO_MANY_BUTTONS:          return "te veel knoppen (max 14)";
        case PANEL_MAP_ERR_PIN_OUT_OF_RANGE:          return "pin buiten 0..15";
        case PANEL_MAP_ERR_BUTTON_ON_OUTPUT_ONLY_PIN: return "knop op GPA7/GPB7 (alleen uitgang)";
        case PANEL_MAP_ERR_DUPLICATE_PIN:             return "pin dubbel gebruikt";
        case PANEL_MAP_ERR_BAD_PERSON_CHANNEL:        return "ongeldig persoonskanaal";
        default:                                      return "?";
    }
}
