#ifndef UHURA_CORE_RX_TALK_TRACKER_H
#define UHURA_CORE_RX_TALK_TRACKER_H

#include "core/crypto_identity.h"
#include "core/types.h"

/* =========================================================================
 * Received Talk Tracker: which incoming audio may become a stored message
 * (docs/DESIGN_MESSAGES.md phase 1). Pure, bounded, host-tested.
 *
 * IntercomCore feeds it AFTER decryption; the live path (jitter buffer,
 * DuplexGate) is not touched. It emits a bounded queue of events that the
 * platform passes to MessageInbox_Owned.
 *
 * Rule 1 (Care audio is never stored) is enforced HERE, in core:
 *   - Only a talk that starts with a normal TALK_START (no CARE flag) opens.
 *   - AUDIO is forwarded only for that open (sender, session); a closed
 *     session never reopens.
 *   - Anything with the CARE flag produces no event at all.
 *   - The audio of a Care-Listen window (AUTO_REPLY_TX) has no TALK_START
 *     and reuses the sender's previous session id, so it never matches an
 *     open talk. As defence in depth, starting our own Care call to X
 *     closes any open talk of X first (on_local_care_call).
 *   - A talk without frames for UHURA_RX_TALK_IDLE_CLOSE_US closes (lost
 *     TALK_END), so it cannot stay open into a later Care window.
 * ========================================================================= */

enum {
    UHURA_RX_EVENT_CAPACITY      = 32U,       /* Drained every 20 ms frame */
    UHURA_RX_TALK_IDLE_CLOSE_US  = 2000000U   /* 2 s without frames = ended */
};

typedef enum {
    RX_TALK_EVENT_STARTED = 1,
    RX_TALK_EVENT_FRAME   = 2,
    RX_TALK_EVENT_ENDED   = 3
} RxTalkEventKind;

typedef enum {
    RX_TALK_END_NORMAL  = 0, /* TALK_END received */
    RX_TALK_END_IDLE    = 1, /* No frames for 2 s */
    RX_TALK_END_CARE    = 2, /* Closed because we start a Care call to this peer */
    RX_TALK_END_REPLACED = 3 /* A new session of the same sender started */
} RxTalkEndReason;

typedef struct {
    RxTalkEventKind kind;
    StationId       sender;
    NodeId          sender_node;
    TalkSessionId   session;
    SeqNum          seq;          /* FRAME */
    bool            all_call;     /* STARTED: sent to everyone */
    RxTalkEndReason end_reason;   /* ENDED */
    uint8_t         opus[UHURA_MAX_OPUS_BYTES]; /* FRAME: copy (no loan is kept) */
    uint16_t        opus_len;
    bool            is_valid;
} RxTalkEvent_Owned;

typedef struct {
    TalkSessionId   session;
    NodeId          node;
    MonotonicTimeUs last_activity;
    bool            is_open;
} RxOpenTalk;

typedef struct {
    RxOpenTalk        open[UHURA_MAX_PEERS];             /* Index = station id - 1 */
    RxTalkEvent_Owned events[UHURA_RX_EVENT_CAPACITY];
    uint16_t          head;
    uint16_t          tail;
    uint16_t          count;
    uint32_t          dropped_events;                    /* Queue full: message incomplete */
    bool              is_initialized;
} RxTalkTracker_Owned;

typedef struct {
    StationId       sender;
    NodeId          sender_node;
    TalkSessionId   session;
    bool            care_flag;   /* CARE_CALL_START or WIRE_FLAG_CARE_CALL */
    bool            all_call;
    MonotonicTimeUs now;
} RxTalkHeaderParams;

typedef struct {
    RxTalkHeaderParams header;
    SeqNum             seq;
    ByteSlice_Loaned   opus;
} RxTalkAudioParams;

void RxTalkTracker_init(RxTalkTracker_Owned *ctx);

void RxTalkTracker_on_talk_start(RxTalkTracker_Owned *ctx, RxTalkHeaderParams params);
void RxTalkTracker_on_audio(RxTalkTracker_Owned *ctx, RxTalkAudioParams params);
void RxTalkTracker_on_talk_end(RxTalkTracker_Owned *ctx, RxTalkHeaderParams params);

/* We start a Care call to these peers: close their open talks first */
void RxTalkTracker_on_local_care_call(RxTalkTracker_Owned *ctx, TargetPeerMask targets);

/* Closes talks that went idle (lost TALK_END) */
void RxTalkTracker_tick(RxTalkTracker_Owned *ctx, MonotonicTimeUs now);

/* Moves the oldest event out (source slot invalidated). False when empty. */
NODISCARD bool RxTalkTracker_pop(RxTalkTracker_Owned *ctx, RxTalkEvent_Owned *out);

#endif /* UHURA_CORE_RX_TALK_TRACKER_H */
