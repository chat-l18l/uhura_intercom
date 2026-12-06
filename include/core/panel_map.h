#ifndef UHURA_CORE_PANEL_MAP_H
#define UHURA_CORE_PANEL_MAP_H

#include "core/types.h"

/* =========================================================================
 * Button-Panel Pin Map for an MCP23017 16-bit I/O Expander (pure, host-tested)
 *
 * Datasheet: docs/datasheets/microchip_mcp23017_datasheet.pdf (DS20001952D)
 *   - Expander pin index: 0..7 = GPA0..GPA7, 8..15 = GPB0..GPB7
 *     (with IOCON.BANK = 0 a 2-byte read of GPIOA/GPIOB gives A in the low byte).
 *   - GPA7 and GPB7 are "Output only (MCP23017)" since Rev. D (Table 2-1,
 *     Section 3.5.1): they can NEVER be a button.
 *   - IODIR: 1 = input, 0 = output (POR value 0xFF). GPPU: 1 = weak pull-up
 *     (40..115 uA at VDD = 5 V, pin at VSS: parameter D070).
 *
 * Electrical convention (UHURA panel):
 *   - Buttons switch the pin to GND, using the internal pull-up -> pressed = 0.
 *   - The red MIC-ON LED sinks into its pin (anode via resistor to 3V3)
 *     -> LED on = output 0. It is a plain LED on purpose: the privacy lamp may
 *     never depend on a WS2812 chain or a colour value.
 *   - Outputs are ONLY the MIC LED pin plus GPA7/GPB7 (output only), all HIGH
 *     when idle. Every other pin, used or spare, is an input with pull-up:
 *     a button soldered later onto a spare pin then shorts nothing to GND.
 * ========================================================================= */

enum {
    UHURA_EXPANDER_PIN_COUNT = 16U,
    UHURA_EXPANDER_GPA7      = 7U,   /* Output only (DS20001952D Table 2-1) */
    UHURA_EXPANDER_GPB7      = 15U,  /* Output only (DS20001952D Table 2-1) */
    UHURA_PANEL_MAX_BUTTONS  = 14U   /* 16 pins minus the two output-only pins */
};

typedef struct { uint8_t  index; } ExpanderPin;      /* 0..15, see mapping above */
typedef struct { uint16_t bits;  } ExpanderPortBits; /* Bit n = expander pin n (1 = HIGH / set) */
typedef struct { uint8_t  index; } PanelButtonIndex; /* 0..UHURA_PANEL_MAX_BUTTONS-1 */
typedef struct { uint16_t bits;  } PanelButtonMask;  /* Bit n = logical button n */

typedef enum {
    PANEL_BUTTON_ROLE_PERSON   = 0, /* Hold = talk only to the person on this channel */
    PANEL_BUTTON_ROLE_ALL_CALL = 1, /* Hold = talk to everyone */
    PANEL_BUTTON_ROLE_MESSAGES = 2  /* Short = play next message, 2 s = "alles gezien" */
} PanelButtonRole;

typedef struct {
    ExpanderPin     pin;
    PanelButtonRole role;
    uint8_t         person_channel; /* PERSON only: 0-based channel (button n -> NodeId later) */
} PanelButtonDef;

typedef struct {
    PanelButtonDef buttons[UHURA_PANEL_MAX_BUTTONS];
    uint8_t        button_count;
    ExpanderPin    mic_led_pin;     /* Red MIC-ON LED, active LOW */
} PanelPinMap;

typedef enum {
    PANEL_MAP_OK = 0,
    PANEL_MAP_ERR_TOO_MANY_BUTTONS,
    PANEL_MAP_ERR_PIN_OUT_OF_RANGE,
    PANEL_MAP_ERR_BUTTON_ON_OUTPUT_ONLY_PIN, /* GPA7 / GPB7 */
    PANEL_MAP_ERR_DUPLICATE_PIN,
    PANEL_MAP_ERR_BAD_PERSON_CHANNEL
} PanelMapError;

/* Register images derived from a validated map (what the driver writes) */
typedef struct {
    ExpanderPortBits iodir;      /* 1 = input: every pin except MIC LED, GPA7, GPB7 */
    ExpanderPortBits gppu;       /* Pull-up on every input */
    ExpanderPortBits olat_idle;  /* All outputs HIGH: MIC LED off */
} PanelRegisterImage;

typedef struct {
    bool mic_on; /* Red LED: TRANSMITTING or AUTO_REPLY_TX (DESIGN_CARE_LISTEN 4.5) */
} PanelOutputState;

/* Checks every rule above; the board profile must pass this at boot. */
NODISCARD PanelMapError PanelPinMap_validate(const PanelPinMap *map);

/* Pre: PanelPinMap_validate(map) == PANEL_MAP_OK */
NODISCARD PanelRegisterImage PanelPinMap_register_image(const PanelPinMap *map);

/* Output latch for the given state (MIC LED pin LOW when mic_on, rest HIGH). */
NODISCARD ExpanderPortBits PanelPinMap_output_latch(const PanelPinMap *map, PanelOutputState state);

/* Raw port sample -> pressed buttons (active LOW). Output pins are ignored. */
NODISCARD PanelButtonMask PanelPinMap_pressed_from_port(const PanelPinMap *map, ExpanderPortBits raw);

NODISCARD const char *PanelMapError_name(PanelMapError err);

#endif /* UHURA_CORE_PANEL_MAP_H */
