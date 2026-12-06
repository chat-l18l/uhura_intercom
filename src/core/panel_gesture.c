#include "core/panel_gesture.h"

#include <string.h>

void PanelGesture_init(PanelGesture_Owned *ctx, DurationMs long_after) {
    assert(ctx != NULL);
    assert(long_after.ms > 0U);
    memset(ctx, 0, sizeof(*ctx));
    ctx->long_after     = long_after;
    ctx->is_initialized = true;
}

void PanelGesture_on_press(PanelGesture_Owned *ctx, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    ctx->pressed_at = now;
    ctx->held       = true;
    ctx->long_fired = false;
}

NODISCARD static bool long_elapsed(const PanelGesture_Owned *ctx, MonotonicTimeUs now) {
    return (now.us >= ctx->pressed_at.us) &&
           ((now.us - ctx->pressed_at.us) >= ((uint64_t)ctx->long_after.ms * 1000U));
}

NODISCARD PanelGestureKind PanelGesture_on_release(PanelGesture_Owned *ctx, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (!ctx->held) {
        return GESTURE_NONE;
    }
    ctx->held = false;
    if (ctx->long_fired) {
        return GESTURE_NONE;
    }
    /* Released exactly at/after the limit without a tick in between: still long */
    return long_elapsed(ctx, now) ? GESTURE_LONG_PRESS : GESTURE_SHORT_PRESS;
}

NODISCARD PanelGestureKind PanelGesture_tick(PanelGesture_Owned *ctx, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (!ctx->held || ctx->long_fired || !long_elapsed(ctx, now)) {
        return GESTURE_NONE;
    }
    ctx->long_fired = true;
    return GESTURE_LONG_PRESS;
}

void PanelGesture_cancel(PanelGesture_Owned *ctx) {
    assert(ctx != NULL);
    ctx->held       = false;
    ctx->long_fired = false;
}
