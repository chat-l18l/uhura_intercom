#include "core/panel_input.h"

#include <string.h>

static_assert(UHURA_PANEL_DEBOUNCE_SAMPLES >= 1U && UHURA_PANEL_DEBOUNCE_SAMPLES < 255U,
              "Debounce counter must fit uint8_t");

NODISCARD PanelMapError PanelInput_init(PanelInput_Owned *ctx, const PanelPinMap *map) {
    assert(ctx != NULL);
    assert(map != NULL);

    memset(ctx, 0, sizeof(*ctx));
    const PanelMapError err = PanelPinMap_validate(map);
    if (err != PANEL_MAP_OK) {
        return err;
    }
    ctx->map            = *map;
    ctx->stable         = (PanelButtonMask){ .bits = 0U };
    ctx->is_initialized = true;
    return PANEL_MAP_OK;
}

NODISCARD PanelButtonEvents PanelInput_feed(PanelInput_Owned *ctx, ExpanderPortBits raw) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(ctx->map.button_count <= UHURA_PANEL_MAX_BUTTONS);

    const uint16_t now     = PanelPinMap_pressed_from_port(&ctx->map, raw).bits;
    uint16_t       pressed  = 0U;
    uint16_t       released = 0U;

    for (uint8_t i = 0U; i < ctx->map.button_count; ++i) {
        const uint16_t bit = (uint16_t)(1U << i);
        if ((now & bit) == (ctx->stable.bits & bit)) {
            ctx->disagree[i] = 0U; /* Bounce back: start counting again */
            continue;
        }
        ctx->disagree[i] = (uint8_t)(ctx->disagree[i] + 1U);
        if (ctx->disagree[i] < (uint8_t)UHURA_PANEL_DEBOUNCE_SAMPLES) {
            continue;
        }
        ctx->disagree[i]  = 0U;
        ctx->stable.bits  = (uint16_t)(ctx->stable.bits ^ bit);
        if ((ctx->stable.bits & bit) != 0U) {
            pressed = (uint16_t)(pressed | bit);
        } else {
            released = (uint16_t)(released | bit);
        }
    }

    assert((pressed & released) == 0U);
    return (PanelButtonEvents){
        .pressed  = { .bits = pressed },
        .released = { .bits = released },
        .held     = ctx->stable
    };
}

NODISCARD PanelButtonEvents PanelInput_feed_lost(PanelInput_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    const PanelButtonEvents ev = {
        .pressed  = { .bits = 0U },
        .released = ctx->stable,
        .held     = { .bits = 0U }
    };
    ctx->stable = (PanelButtonMask){ .bits = 0U };
    memset(ctx->disagree, 0, sizeof(ctx->disagree));
    return ev;
}

NODISCARD PanelButtonMask PanelInput_held(const PanelInput_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->stable;
}

NODISCARD bool PanelButtonMask_contains(PanelButtonMask mask, PanelButtonIndex button) {
    assert(button.index < UHURA_PANEL_MAX_BUTTONS);
    return (mask.bits & (1U << button.index)) != 0U;
}
