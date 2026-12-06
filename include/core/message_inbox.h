#ifndef UHURA_CORE_MESSAGE_INBOX_H
#define UHURA_CORE_MESSAGE_INBOX_H

#include "core/rx_talk_tracker.h"
#include "core/types.h"

/* =========================================================================
 * Message Inbox (docs/DESIGN_MESSAGES.md phase 1). Pure, bounded, no malloc.
 *
 * Two independent parts:
 *   1. Per-person reply state (keyed by NodeId): "unanswered" drives the
 *      pulsing LED. Survives the audio being overwritten.
 *   2. Recorded talks (Opus, ring of UHURA_INBOX_MAX_MESSAGES) for playback.
 *
 * Conversation rule (approved 2026-12-06): a talk from X only OPENS a new
 * conversation when we did not talk to X within conversation_window before
 * it started. Only an opener that gets no answer within unanswered_after
 * becomes "unanswered". So the last speaker of a normal conversation never
 * leaves a notification at the other side.
 * Answer = we start talking to X (personally or to everyone).
 *
 * All times are LOCAL receiver settings (MessageInboxConfigParams), never
 * on the wire; defaults 60 s, 120 s and 24 h (heard messages expire).
 *
 * Privacy: every way a message leaves (delete, expiry, pushed out by the
 * 11th, ring overwrite) first zeroes its Opus bytes in the pool.
 *
 * Time: MonotonicTimeUs only (Invariant #2). Storage: RAM/PSRAM only, never
 * flash (Invariants #3/#7). Care audio never arrives here (RxTalkTracker).
 * ========================================================================= */

enum {
    UHURA_INBOX_MAX_MESSAGES     = 10U,
    UHURA_INBOX_MAX_FRAMES       = 3000U,     /* 60 s per message at 20 ms */
    UHURA_INBOX_POOL_BYTES       = 1048576U,  /* 1 MB Opus ring (~3.5 min at 36 kbps) */
    UHURA_INBOX_MIN_FRAMES       = 20U,       /* < 0.4 s = accidental press: not kept */
    UHURA_INBOX_MAX_PEERS        = UHURA_MAX_PEERS,
    UHURA_INBOX_DEFAULT_UNANSWERED_MS   = 60000U,
    UHURA_INBOX_DEFAULT_CONVERSATION_MS = 120000U,
    UHURA_INBOX_DEFAULT_HEARD_EXPIRY_MS = 86400000U  /* 24 h after reception */
};

typedef struct {
    DurationMs unanswered_after;    /* Opener without answer -> unanswered */
    DurationMs conversation_window; /* Our talk to X keeps a conversation open this long */
    DurationMs heard_expiry;        /* HEARD messages older than this (since reception) are
                                     * removed and wiped; 0 = never. Unheard ones stay. */
} MessageInboxConfigParams;

typedef struct {
    const NodeId *ids;
    uint8_t       count;
} NodeIdSlice_Loaned;

typedef enum {
    LOCAL_TALK_STARTED = 0,
    LOCAL_TALK_ENDED   = 1
} LocalTalkPhase;

typedef struct {
    LocalTalkPhase     phase;
    NodeIdSlice_Loaned targets;  /* The persons we talk to */
    bool               everyone; /* All-Call: counts for every known person */
    MonotonicTimeUs    now;
} LocalTalkParams;

typedef struct { uint8_t index; uint32_t generation; } MessageHandle;

typedef enum {
    MSG_FRAME_OK = 0,
    MSG_FRAME_MISSING,   /* Lost in transit: decoder PLC */
    MSG_FRAME_END,       /* Past the last frame */
    MSG_FRAME_GONE       /* Audio overwritten or message removed */
} MessageFrameResult;

typedef struct {
    NodeId          sender;
    TalkSessionId   session;
    MonotonicTimeUs started;
    FrameCount      frames;        /* Highest seq + 1 */
    bool            opener;        /* Opened a conversation (could become unanswered) */
    bool            heard;         /* Played with the messages button */
    bool            all_call;
    bool            recording;
    bool            audio_available;
    bool            incomplete;    /* Frames dropped (queue full / gap / truncated) */
} MessageInfo;

typedef struct {
    NodeId          node;
    MonotonicTimeUs last_local_talk_end;
    MonotonicTimeUs waiting_deadline;
    bool            has_local_talk;
    bool            local_talking;
    bool            waiting;        /* Opener received, answer clock running */
    bool            unanswered;     /* LED pulses */
    bool            in_use;
} InboxPeerState;

typedef struct {
    MessageInfo info;
    uint32_t    span_start;         /* Ring offset of the first stored byte */
    uint32_t    span_len;           /* Ring bytes from span_start up to the write head */
    uint32_t    generation;
    bool        in_use;
} InboxMessageSlot;

typedef struct {
    MessageInboxConfigParams config;
    InboxPeerState   peers[UHURA_INBOX_MAX_PEERS];
    InboxMessageSlot slots[UHURA_INBOX_MAX_MESSAGES];
    uint32_t         frame_offset[UHURA_INBOX_MAX_MESSAGES][UHURA_INBOX_MAX_FRAMES]; /* UINT32_MAX = none */
    uint8_t          pool[UHURA_INBOX_POOL_BYTES]; /* Per frame: [len lo][len hi][opus...] */
    uint32_t         pool_head;
    uint32_t         next_generation;
    uint32_t         evicted_audio;   /* Messages whose audio was overwritten */
    uint32_t         discarded_short; /* Talks below UHURA_INBOX_MIN_FRAMES */
    uint32_t         expired;         /* Heard messages removed after heard_expiry */
    uint32_t         deleted;         /* Removed by the user */
    bool             is_initialized;
} MessageInbox_Owned;

void MessageInbox_init(MessageInbox_Owned *ctx, MessageInboxConfigParams config);

/* Received talk events from IntercomCore_pop_rx_event() (moved in) */
void MessageInbox_on_rx_event(MessageInbox_Owned *ctx, RxTalkEvent_Owned *event, MonotonicTimeUs now);

/* Our own talk, from the talk arbiter (START / STOP) */
void MessageInbox_on_local_talk(MessageInbox_Owned *ctx, LocalTalkParams params);

/* Opener deadlines -> unanswered */
void MessageInbox_tick(MessageInbox_Owned *ctx, MonotonicTimeUs now);

/* Removes one message and OVERWRITES its audio bytes (privacy). Does NOT
 * clear "unanswered": deleting is not answering. False if already gone. */
NODISCARD bool MessageInbox_delete(MessageInbox_Owned *ctx, MessageHandle handle);

/* "Alles gezien": clears every unanswered and waiting state */
void MessageInbox_mark_all_seen(MessageInbox_Owned *ctx);

NODISCARD bool MessageInbox_is_unanswered(const MessageInbox_Owned *ctx, NodeId node);
NODISCARD uint8_t MessageInbox_unanswered_count(const MessageInbox_Owned *ctx);

/* Oldest closed, not yet heard message with audio; else the newest one with
 * audio (replay). False when nothing can be played. */
NODISCARD bool MessageInbox_next_to_play(const MessageInbox_Owned *ctx, MessageHandle *out);
void MessageInbox_mark_heard(MessageInbox_Owned *ctx, MessageHandle handle);

NODISCARD MessageFrameResult MessageInbox_frame(
    const MessageInbox_Owned *ctx,
    MessageHandle             handle,
    FrameCount                index,
    ByteSlice_Loaned         *out
);

/* index 0 = oldest; false past the last message */
NODISCARD bool MessageInbox_handle_at(const MessageInbox_Owned *ctx, uint8_t index, MessageHandle *out);
NODISCARD bool MessageInbox_info_at(const MessageInbox_Owned *ctx, uint8_t index, MessageInfo *out);
NODISCARD bool MessageInbox_info(const MessageInbox_Owned *ctx, MessageHandle handle, MessageInfo *out);

NODISCARD uint32_t MessageInbox_pool_used_bytes(const MessageInbox_Owned *ctx);

#endif /* UHURA_CORE_MESSAGE_INBOX_H */
