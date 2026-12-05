#include "core/loopback_recorder.h"

static_assert(UHURA_LOOPBACK_MAX_FRAMES * UHURA_FRAME_DURATION_MS == 2000U,
              "Loopback recording cap must be exactly 2.0 s");

void LoopbackRecorder_init(LoopbackRecorder_Owned *ctx) {
    assert(ctx != NULL);
    ctx->recorded       = 0U;
    ctx->played         = 0U;
    ctx->state          = RECORDER_IDLE;
    ctx->is_initialized = true;
}

NODISCARD bool LoopbackRecorder_start(LoopbackRecorder_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (ctx->state != RECORDER_IDLE) {
        return false;
    }
    ctx->recorded = 0U;
    ctx->played   = 0U;
    ctx->state    = RECORDER_RECORDING;
    return true;
}

NODISCARD static RecorderEvent finish_recording(LoopbackRecorder_Owned *ctx, RecorderEvent reason) {
    if (ctx->recorded == 0U) {
        ctx->state = RECORDER_IDLE;
        return RECORDER_EVENT_EMPTY;
    }
    ctx->played = 0U;
    ctx->state  = RECORDER_PLAYING;
    return reason;
}

NODISCARD RecorderEvent LoopbackRecorder_push_capture(
    LoopbackRecorder_Owned * restrict ctx,
    PcmFrame_Owned * restrict         frame_in,
    PttButtonState                    trigger
) {
    assert(ctx != NULL);
    assert(frame_in != NULL);
    assert(ctx->is_initialized);
    assert(ctx->recorded <= UHURA_LOOPBACK_MAX_FRAMES);

    if (ctx->state != RECORDER_RECORDING) {
        return RECORDER_EVENT_IGNORED;
    }
    if (trigger == PTT_RELEASED) {
        return finish_recording(ctx, RECORDER_EVENT_STOPPED_RELEASE);
    }

    assert(frame_in->is_valid);
    PcmFrame_move(&ctx->frames[ctx->recorded], frame_in); /* *frame_in = {0} */
    ctx->recorded = (uint16_t)(ctx->recorded + 1U);

    if (ctx->recorded == UHURA_LOOPBACK_MAX_FRAMES) {
        return finish_recording(ctx, RECORDER_EVENT_STOPPED_FULL);
    }
    return RECORDER_EVENT_NONE;
}

NODISCARD bool LoopbackRecorder_pop_playback(
    LoopbackRecorder_Owned * restrict ctx,
    PcmFrame_Owned * restrict         out
) {
    assert(ctx != NULL);
    assert(out != NULL);
    assert(ctx->is_initialized);

    if (ctx->state != RECORDER_PLAYING || ctx->played >= ctx->recorded) {
        return false;
    }
    *out = ctx->frames[ctx->played]; /* Copy: the recording stays replayable in memory */
    ctx->played = (uint16_t)(ctx->played + 1U);
    if (ctx->played == ctx->recorded) {
        ctx->state = RECORDER_IDLE;
    }
    return true;
}

NODISCARD PcmMonoSliceMut_Loaned LoopbackRecorder_loan_frame_mut(
    LoopbackRecorder_Owned *ctx,
    RecorderFrameIndex      idx
) {
    assert(ctx != NULL);
    assert(ctx->state == RECORDER_PLAYING);
    assert(idx.index >= ctx->played);
    assert(idx.index < ctx->recorded);
    return PcmFrame_loan_mut(&ctx->frames[idx.index]);
}

NODISCARD RecorderState LoopbackRecorder_state(const LoopbackRecorder_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->state;
}

NODISCARD FrameCount LoopbackRecorder_recorded(const LoopbackRecorder_Owned *ctx) {
    assert(ctx != NULL);
    return (FrameCount){ .count = ctx->recorded };
}
