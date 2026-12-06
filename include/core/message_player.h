#ifndef UHURA_CORE_MESSAGE_PLAYER_H
#define UHURA_CORE_MESSAGE_PLAYER_H

#include "core/message_inbox.h"
#include "core/opus_codec.h"

/* =========================================================================
 * Message Player (docs/DESIGN_MESSAGES.md phase 1). Pure, host-tested.
 *
 * Decodes one stored message frame by frame with its OWN Opus decoder (the
 * live RX decoders are never touched). Missing frames: PLC. Click-free: 5 ms
 * fade-in on the first frame, 5 ms fade-out on the frame that ends playback
 * (end of message, message gone, or stop() because live audio has priority).
 * Volume: the same linear user volume as the live speaker path.
 * ========================================================================= */

enum {
    UHURA_PLAYER_FADE_SAMPLES = 240U /* 5 ms at 48 kHz */
};

typedef enum {
    PLAYER_FRAME_IDLE = 0,  /* Not playing: *out is silence */
    PLAYER_FRAME_AUDIO,     /* *out holds message audio */
    PLAYER_FRAME_FINISHED   /* *out holds the faded last frame; player is idle now */
} PlayerFrameResult;

typedef struct {
    OpusDecoder_Owned decoder;
    MessageHandle     handle;
    uint16_t          next_frame;
    uint32_t          plc_frames;      /* Missing frames concealed (this message) */
    uint32_t          decode_errors;
    bool              active;
    bool              first_frame;
    bool              stop_requested;
    bool              is_initialized;
} MessagePlayer_Owned;

NODISCARD CodecError MessagePlayer_init(MessagePlayer_Owned *ctx);

/* Starts (or restarts) playback of one message */
void MessagePlayer_start(MessagePlayer_Owned *ctx, MessageHandle handle);

/* Ends playback with a 5 ms fade on the next frame (live has priority) */
void MessagePlayer_stop(MessagePlayer_Owned *ctx);

NODISCARD bool MessagePlayer_is_active(const MessagePlayer_Owned *ctx);
NODISCARD MessageHandle MessagePlayer_handle(const MessagePlayer_Owned *ctx);

/* One 20 ms frame */
NODISCARD PlayerFrameResult MessagePlayer_next_frame(
    MessagePlayer_Owned      *ctx,
    const MessageInbox_Owned *inbox,
    VolumePercent             volume,
    PcmFrame_Owned           *out
);

#endif /* UHURA_CORE_MESSAGE_PLAYER_H */
