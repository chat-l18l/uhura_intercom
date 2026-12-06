#include "core/rx_talk_tracker.h"

#include <string.h>

static_assert((UHURA_RX_EVENT_CAPACITY & (UHURA_RX_EVENT_CAPACITY - 1U)) == 0U,
              "Event queue capacity must be a power of two");

/* Appends an event; the caller fills it. NULL (and counted) when full. */
NODISCARD static RxTalkEvent_Owned *push_slot(RxTalkTracker_Owned *ctx) {
    if (ctx->count >= (uint16_t)UHURA_RX_EVENT_CAPACITY) {
        ctx->dropped_events += 1U;
        return NULL;
    }
    RxTalkEvent_Owned *ev = &ctx->events[ctx->head];
    memset(ev, 0, sizeof(*ev));
    ev->is_valid = true;
    ctx->head  = (uint16_t)((ctx->head + 1U) & ((uint16_t)UHURA_RX_EVENT_CAPACITY - 1U));
    ctx->count = (uint16_t)(ctx->count + 1U);
    return ev;
}

NODISCARD static RxOpenTalk *open_slot(RxTalkTracker_Owned *ctx, StationId sender) {
    assert(StationId_is_valid(sender));
    return &ctx->open[sender.id - 1U];
}

static void close_talk(RxTalkTracker_Owned *ctx, StationId sender, RxTalkEndReason reason) {
    RxOpenTalk *t = open_slot(ctx, sender);
    if (!t->is_open) {
        return;
    }
    RxTalkEvent_Owned *ev = push_slot(ctx);
    if (ev != NULL) {
        ev->kind        = RX_TALK_EVENT_ENDED;
        ev->sender      = sender;
        ev->sender_node = t->node;
        ev->session     = t->session;
        ev->end_reason  = reason;
    }
    t->is_open = false;
}

void RxTalkTracker_init(RxTalkTracker_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->is_initialized = true;
}

void RxTalkTracker_on_talk_start(RxTalkTracker_Owned *ctx, RxTalkHeaderParams params) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (params.care_flag || !StationId_is_valid(params.sender)) {
        return; /* Rule 1: Care audio never becomes a message */
    }
    RxOpenTalk *t = open_slot(ctx, params.sender);
    if (t->is_open) {
        if (t->session.id == params.session.id) {
            t->last_activity = params.now; /* Repeated TALK_START (UDP) */
            return;
        }
        close_talk(ctx, params.sender, RX_TALK_END_REPLACED);
    }
    *t = (RxOpenTalk){ .session = params.session, .node = params.sender_node,
                       .last_activity = params.now, .is_open = true };

    RxTalkEvent_Owned *ev = push_slot(ctx);
    if (ev != NULL) {
        ev->kind        = RX_TALK_EVENT_STARTED;
        ev->sender      = params.sender;
        ev->sender_node = params.sender_node;
        ev->session     = params.session;
        ev->all_call    = params.all_call;
    }
}

void RxTalkTracker_on_audio(RxTalkTracker_Owned *ctx, RxTalkAudioParams params) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    const RxTalkHeaderParams *h = &params.header;
    if (h->care_flag || !StationId_is_valid(h->sender)) {
        return;
    }
    RxOpenTalk *t = open_slot(ctx, h->sender);
    if (!t->is_open || (t->session.id != h->session.id)) {
        return; /* No TALK_START for this session (e.g. a Care-Listen window): never stored */
    }
    if ((params.opus.data == NULL) || (params.opus.len == 0U) ||
        (params.opus.len > (size_t)UHURA_MAX_OPUS_BYTES)) {
        return;
    }
    t->last_activity = h->now;

    RxTalkEvent_Owned *ev = push_slot(ctx);
    if (ev != NULL) {
        ev->kind        = RX_TALK_EVENT_FRAME;
        ev->sender      = h->sender;
        ev->sender_node = t->node;
        ev->session     = h->session;
        ev->seq         = params.seq;
        memcpy(ev->opus, params.opus.data, params.opus.len);
        ev->opus_len    = (uint16_t)params.opus.len;
    }
}

void RxTalkTracker_on_talk_end(RxTalkTracker_Owned *ctx, RxTalkHeaderParams params) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (!StationId_is_valid(params.sender)) {
        return;
    }
    const RxOpenTalk *t = open_slot(ctx, params.sender);
    if (t->is_open && (t->session.id == params.session.id)) {
        close_talk(ctx, params.sender, RX_TALK_END_NORMAL);
    }
}

void RxTalkTracker_on_local_care_call(RxTalkTracker_Owned *ctx, TargetPeerMask targets) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        const StationId st = { .id = id };
        if (TargetPeerMask_contains(targets, st)) {
            close_talk(ctx, st, RX_TALK_END_CARE);
        }
    }
}

void RxTalkTracker_tick(RxTalkTracker_Owned *ctx, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        const RxOpenTalk *t = &ctx->open[id - 1U];
        if (t->is_open && (now.us > t->last_activity.us) &&
            ((now.us - t->last_activity.us) > (uint64_t)UHURA_RX_TALK_IDLE_CLOSE_US)) {
            close_talk(ctx, (StationId){ .id = id }, RX_TALK_END_IDLE);
        }
    }
}

NODISCARD bool RxTalkTracker_pop(RxTalkTracker_Owned *ctx, RxTalkEvent_Owned *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    if (ctx->count == 0U) {
        *out = (RxTalkEvent_Owned){0};
        return false;
    }
    RxTalkEvent_Owned *slot = &ctx->events[ctx->tail];
    assert(slot->is_valid);
    *out = *slot;
    *slot = (RxTalkEvent_Owned){0}; /* Move: source invalidated */
    ctx->tail  = (uint16_t)((ctx->tail + 1U) & ((uint16_t)UHURA_RX_EVENT_CAPACITY - 1U));
    ctx->count = (uint16_t)(ctx->count - 1U);
    return true;
}
