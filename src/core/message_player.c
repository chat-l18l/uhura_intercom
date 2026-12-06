#include "core/message_player.h"

#include <string.h>

static_assert((uint32_t)UHURA_PLAYER_FADE_SAMPLES < (uint32_t)UHURA_SAMPLES_PER_FRAME, "Fade must fit in one frame");

static void apply_volume(PcmFrame_Owned *pcm, VolumePercent volume) {
    if (volume.pct >= 100U) {
        return;
    }
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        pcm->samples[i] = (int16_t)(((int32_t)pcm->samples[i] * (int32_t)volume.pct) / 100);
    }
}

static void fade_in(PcmFrame_Owned *pcm) {
    for (size_t i = 0U; i < (size_t)UHURA_PLAYER_FADE_SAMPLES; ++i) {
        pcm->samples[i] = (int16_t)(((int32_t)pcm->samples[i] * (int32_t)i) / (int32_t)UHURA_PLAYER_FADE_SAMPLES);
    }
}

/* Ramp to zero over the first 5 ms, then silence: a click-free end */
static void fade_out(PcmFrame_Owned *pcm) {
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const int32_t w = (i < (size_t)UHURA_PLAYER_FADE_SAMPLES)
                              ? (int32_t)((size_t)UHURA_PLAYER_FADE_SAMPLES - i) : 0;
        pcm->samples[i] = (int16_t)(((int32_t)pcm->samples[i] * w) / (int32_t)UHURA_PLAYER_FADE_SAMPLES);
    }
}

NODISCARD CodecError MessagePlayer_init(MessagePlayer_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    const CodecError err = OpusDecoder_init(&ctx->decoder);
    ctx->is_initialized = (err == CODEC_OK);
    return err;
}

void MessagePlayer_start(MessagePlayer_Owned *ctx, MessageHandle handle) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    OpusDecoder_reset(&ctx->decoder);
    ctx->handle         = handle;
    ctx->next_frame     = 0U;
    ctx->plc_frames     = 0U;
    ctx->active         = true;
    ctx->first_frame    = true;
    ctx->stop_requested = false;
}

void MessagePlayer_stop(MessagePlayer_Owned *ctx) {
    assert(ctx != NULL);
    if (ctx->active) {
        ctx->stop_requested = true;
    }
}

NODISCARD bool MessagePlayer_is_active(const MessagePlayer_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->active;
}

NODISCARD MessageHandle MessagePlayer_handle(const MessagePlayer_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->handle;
}

/* Decodes frame `index`; PLC for a gap or a decode error */
static void decode_one(MessagePlayer_Owned *ctx, const MessageInbox_Owned *inbox, uint16_t index,
                       PcmFrame_Owned *out, MessageFrameResult *res) {
    ByteSlice_Loaned opus = { .data = NULL, .len = 0U };
    *res = MessageInbox_frame(inbox, ctx->handle, (FrameCount){ .count = index }, &opus);
    if (*res == MSG_FRAME_OK) {
        if (OpusDecoder_decode_packet(&ctx->decoder, opus, out) == CODEC_OK) {
            return;
        }
        ctx->decode_errors += 1U;
    }
    if ((*res == MSG_FRAME_OK) || (*res == MSG_FRAME_MISSING)) {
        ctx->plc_frames += 1U;
        if (OpusDecoder_decode_plc(&ctx->decoder, out) != CODEC_OK) {
            PcmFrame_init_silence(out);
        }
    }
}

NODISCARD PlayerFrameResult MessagePlayer_next_frame(
    MessagePlayer_Owned      *ctx,
    const MessageInbox_Owned *inbox,
    VolumePercent             volume,
    PcmFrame_Owned           *out
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(inbox != NULL);
    assert(out != NULL);

    PcmFrame_init_silence(out);
    if (!ctx->active) {
        return PLAYER_FRAME_IDLE;
    }

    MessageFrameResult res = MSG_FRAME_END;
    decode_one(ctx, inbox, ctx->next_frame, out, &res);

    if ((res == MSG_FRAME_END) || (res == MSG_FRAME_GONE)) {
        /* Past the last frame: one concealed frame, faded out, ends without a click */
        if (OpusDecoder_decode_plc(&ctx->decoder, out) != CODEC_OK) {
            PcmFrame_init_silence(out);
        }
        ctx->stop_requested = true;
    }
    ctx->next_frame = (uint16_t)(ctx->next_frame + 1U);

    if (ctx->first_frame) {
        fade_in(out);
        ctx->first_frame = false;
    }
    apply_volume(out, volume);

    if (ctx->stop_requested) {
        fade_out(out);
        ctx->active         = false;
        ctx->stop_requested = false;
        return PLAYER_FRAME_FINISHED;
    }
    return PLAYER_FRAME_AUDIO;
}
