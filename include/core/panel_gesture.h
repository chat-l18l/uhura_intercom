#ifndef UHURA_CORE_PANEL_GESTURE_H
#define UHURA_CORE_PANEL_GESTURE_H

#include "core/types.h"

/* =========================================================================
 * Short press vs. long press for one button (messages button, phase 1).
 * Pure, monotonic time only, host-tested.
 *
 *   press ... release before long_after  -> SHORT on release
 *   press ... held for long_after         -> LONG once, while still held
 *                                            (immediate feedback); the
 *                                            later release reports nothing
 * ========================================================================= */

enum {
    UHURA_GESTURE_DEFAULT_LONG_MS = 2000U
};

typedef enum {
    GESTURE_NONE = 0,
    GESTURE_SHORT_PRESS,
    GESTURE_LONG_PRESS
} PanelGestureKind;

typedef struct {
    DurationMs      long_after;
    MonotonicTimeUs pressed_at;
    bool            held;
    bool            long_fired;
    bool            is_initialized;
} PanelGesture_Owned;

void PanelGesture_init(PanelGesture_Owned *ctx, DurationMs long_after);

void PanelGesture_on_press(PanelGesture_Owned *ctx, MonotonicTimeUs now);
NODISCARD PanelGestureKind PanelGesture_on_release(PanelGesture_Owned *ctx, MonotonicTimeUs now);
NODISCARD PanelGestureKind PanelGesture_tick(PanelGesture_Owned *ctx, MonotonicTimeUs now);

/* Fail-safe (panel lost): forget the press without a gesture */
void PanelGesture_cancel(PanelGesture_Owned *ctx);

#endif /* UHURA_CORE_PANEL_GESTURE_H */
