#ifndef UHURA_CORE_PANEL_INPUT_H
#define UHURA_CORE_PANEL_INPUT_H

#include "core/panel_map.h"

/* =========================================================================
 * Button Debouncer & Edge Events (pure, host-tested)
 *
 * Fed once per 20 ms audio frame with the raw MCP23017 port sample. A button
 * changes state only after UHURA_PANEL_DEBOUNCE_SAMPLES consecutive samples
 * disagree with its stable state, per button (one bouncing button never delays
 * another). Press latency: 20..40 ms.
 *
 * Safety: when the expander cannot be read (I2C error, unplugged, brown-out),
 * the platform calls PanelInput_feed_lost(). Every held button is then
 * released at once, so a talk button can never stay "stuck" with the
 * microphone open.
 * ========================================================================= */

enum {
    UHURA_PANEL_DEBOUNCE_SAMPLES = 2U /* 2 x 20 ms */
};

typedef struct {
    PanelButtonMask pressed;  /* Became pressed this sample */
    PanelButtonMask released; /* Became released this sample */
    PanelButtonMask held;     /* Debounced state after this sample */
} PanelButtonEvents;

typedef struct {
    PanelPinMap     map;                                   /* Copied value, validated at init */
    PanelButtonMask stable;                                /* Debounced pressed state */
    uint8_t         disagree[UHURA_PANEL_MAX_BUTTONS];     /* Consecutive samples != stable */
    bool            is_initialized;
} PanelInput_Owned;

/* Returns the map validation result; on error the context stays uninitialized. */
NODISCARD PanelMapError PanelInput_init(PanelInput_Owned *ctx, const PanelPinMap *map);

NODISCARD PanelButtonEvents PanelInput_feed(PanelInput_Owned *ctx, ExpanderPortBits raw);

/* Expander unreadable: release everything that is held (fail-safe). */
NODISCARD PanelButtonEvents PanelInput_feed_lost(PanelInput_Owned *ctx);

NODISCARD PanelButtonMask PanelInput_held(const PanelInput_Owned *ctx);

NODISCARD bool PanelButtonMask_contains(PanelButtonMask mask, PanelButtonIndex button);

#endif /* UHURA_CORE_PANEL_INPUT_H */
