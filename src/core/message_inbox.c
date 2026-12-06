#include "core/message_inbox.h"

#include <string.h>

enum {
    FRAME_HEADER_BYTES = 2U,          /* Little-endian Opus length before each frame */
    NO_FRAME           = 0xFFFFFFFFU
};

static_assert((uint32_t)UHURA_INBOX_MAX_FRAMES * ((uint32_t)UHURA_MAX_OPUS_BYTES + FRAME_HEADER_BYTES) <
                  (uint32_t)UHURA_INBOX_POOL_BYTES,
              "One full-length message must always fit in the ring (no self-overwrite)");
static_assert((uint32_t)UHURA_INBOX_MAX_FRAMES <= 65535U, "FrameCount holds the frame index");

/* ---- ring helpers ------------------------------------------------------- */

/* Does ring interval [a, a+la) overlap [b, b+lb) (b+lb <= pool, la < pool)? */
NODISCARD static bool ring_overlap(uint32_t a, uint32_t la, uint32_t b, uint32_t lb) {
    const uint32_t p = (uint32_t)UHURA_INBOX_POOL_BYTES;
    if ((la == 0U) || (lb == 0U)) {
        return false;
    }
    const uint32_t b_in_a = (b + p - a) % p;
    const uint32_t a_in_b = (a + p - b) % p;
    return (b_in_a < la) || (a_in_b < lb);
}

/* Zeroes every stored frame (length header + Opus bytes) of one message and
 * forgets the offsets: received speech never lingers in the pool */
static void wipe_frames(MessageInbox_Owned *ctx, uint8_t slot) {
    for (uint32_t i = 0U; i < (uint32_t)UHURA_INBOX_MAX_FRAMES; ++i) {
        const uint32_t off = ctx->frame_offset[slot][i];
        if (off != NO_FRAME) {
            const uint32_t len = (uint32_t)ctx->pool[off] | ((uint32_t)ctx->pool[off + 1U] << 8);
            assert((off + FRAME_HEADER_BYTES + len) <= (uint32_t)UHURA_INBOX_POOL_BYTES);
            memset(&ctx->pool[off], 0, FRAME_HEADER_BYTES + len);
            ctx->frame_offset[slot][i] = NO_FRAME;
        }
    }
}

static void drop_audio(MessageInbox_Owned *ctx, uint8_t slot) {
    InboxMessageSlot *m = &ctx->slots[slot];
    if (!m->info.audio_available) {
        return;
    }
    wipe_frames(ctx, slot);
    m->info.audio_available = false;
    m->info.incomplete      = true;
    m->span_len             = 0U;
    ctx->evicted_audio += 1U;
}

static void free_slot(MessageInbox_Owned *ctx, uint8_t slot) {
    wipe_frames(ctx, slot);
    memset(&ctx->slots[slot], 0, sizeof(ctx->slots[slot]));
}

/* ---- peers ---------------------------------------------------------------- */

NODISCARD static InboxPeerState *find_peer(MessageInbox_Owned *ctx, NodeId node) {
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
        if (ctx->peers[i].in_use && (ctx->peers[i].node.val == node.val)) {
            return &ctx->peers[i];
        }
    }
    return NULL;
}

/* Finds or adds; a full table reuses an entry that carries no notification */
NODISCARD static InboxPeerState *find_or_add_peer(MessageInbox_Owned *ctx, NodeId node) {
    InboxPeerState *p = find_peer(ctx, node);
    if (p != NULL) {
        return p;
    }
    InboxPeerState *victim = NULL;
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
        InboxPeerState *c = &ctx->peers[i];
        if (!c->in_use) {
            victim = c;
            break;
        }
        if (!c->unanswered && !c->waiting && !c->local_talking &&
            ((victim == NULL) || (c->last_local_talk_end.us < victim->last_local_talk_end.us))) {
            victim = c;
        }
    }
    if (victim == NULL) {
        return NULL;
    }
    *victim = (InboxPeerState){ .node = node, .in_use = true };
    return victim;
}

/* ---- messages --------------------------------------------------------------- */

NODISCARD static int find_recording(const MessageInbox_Owned *ctx, NodeId node, TalkSessionId session) {
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++i) {
        const InboxMessageSlot *m = &ctx->slots[i];
        if (m->in_use && m->info.recording && (m->info.sender.val == node.val) &&
            (m->info.session.id == session.id)) {
            return (int)i;
        }
    }
    return -1;
}

/* Free slot, else the oldest closed one, else the oldest at all */
NODISCARD static uint8_t take_slot(MessageInbox_Owned *ctx) {
    int oldest_closed = -1;
    int oldest_any    = -1;
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++i) {
        const InboxMessageSlot *m = &ctx->slots[i];
        if (!m->in_use) {
            return i;
        }
        if ((oldest_any < 0) || (m->info.started.us < ctx->slots[oldest_any].info.started.us)) {
            oldest_any = (int)i;
        }
        if (!m->info.recording &&
            ((oldest_closed < 0) || (m->info.started.us < ctx->slots[oldest_closed].info.started.us))) {
            oldest_closed = (int)i;
        }
    }
    const uint8_t victim = (uint8_t)((oldest_closed >= 0) ? oldest_closed : oldest_any);
    if (ctx->slots[victim].info.audio_available) {
        ctx->evicted_audio += 1U;
    }
    free_slot(ctx, victim);
    return victim;
}

static void on_started(MessageInbox_Owned *ctx, const RxTalkEvent_Owned *ev, MonotonicTimeUs now) {
    InboxPeerState *peer = find_or_add_peer(ctx, ev->sender_node);
    const uint64_t window_us = (uint64_t)ctx->config.conversation_window.ms * 1000U;
    const bool in_conversation = (peer != NULL) &&
        (peer->local_talking ||
         (peer->has_local_talk && (now.us >= peer->last_local_talk_end.us) &&
          ((now.us - peer->last_local_talk_end.us) <= window_us)));

    const uint8_t s = take_slot(ctx);
    InboxMessageSlot *m = &ctx->slots[s];
    ctx->next_generation += 1U;
    *m = (InboxMessageSlot){
        .info = {
            .sender = ev->sender_node, .session = ev->session, .started = now,
            .frames = { .count = 0U }, .opener = !in_conversation, .all_call = ev->all_call,
            .recording = true, .audio_available = true
        },
        .span_start = ctx->pool_head, .span_len = 0U,
        .generation = ctx->next_generation, .in_use = true
    };
    for (uint32_t i = 0U; i < (uint32_t)UHURA_INBOX_MAX_FRAMES; ++i) {
        ctx->frame_offset[s][i] = NO_FRAME;
    }
}

static void on_frame(MessageInbox_Owned *ctx, const RxTalkEvent_Owned *ev) {
    const int si = find_recording(ctx, ev->sender_node, ev->session);
    if (si < 0) {
        return;
    }
    const uint8_t s = (uint8_t)si;
    InboxMessageSlot *m = &ctx->slots[s];
    if (!m->info.audio_available) {
        return;
    }
    const uint32_t idx = ev->seq.num;
    if (idx >= (uint32_t)UHURA_INBOX_MAX_FRAMES) {
        m->info.incomplete = true; /* Truncated at 60 s */
        return;
    }
    if (ctx->frame_offset[s][idx] != NO_FRAME) {
        return; /* Duplicate datagram */
    }
    assert((ev->opus_len > 0U) && (ev->opus_len <= (uint16_t)UHURA_MAX_OPUS_BYTES));

    const uint32_t need = FRAME_HEADER_BYTES + (uint32_t)ev->opus_len;
    uint32_t h = ctx->pool_head;
    if ((h + need) > (uint32_t)UHURA_INBOX_POOL_BYTES) {
        h = 0U; /* Wrap: the tail end stays unused */
    }
    /* Overwrite protection: older audio in [h, h+need) is dropped, never read half */
    for (uint8_t o = 0U; o < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++o) {
        const InboxMessageSlot *other = &ctx->slots[o];
        if ((o != s) && other->in_use && other->info.audio_available &&
            ring_overlap(other->span_start, other->span_len, h, need)) {
            drop_audio(ctx, o);
        }
    }

    ctx->pool[h]      = (uint8_t)(ev->opus_len & 0xFFU);
    ctx->pool[h + 1U] = (uint8_t)(ev->opus_len >> 8);
    memcpy(&ctx->pool[h + FRAME_HEADER_BYTES], ev->opus, ev->opus_len);
    ctx->frame_offset[s][idx] = h;

    const uint32_t end = h + need;
    if (m->span_len == 0U) {
        m->span_start = h;
    }
    m->span_len   = (end + (uint32_t)UHURA_INBOX_POOL_BYTES - m->span_start) % (uint32_t)UHURA_INBOX_POOL_BYTES;
    ctx->pool_head = (end == (uint32_t)UHURA_INBOX_POOL_BYTES) ? 0U : end;
    if ((idx + 1U) > m->info.frames.count) {
        m->info.frames.count = (uint16_t)(idx + 1U);
    }
}

static void on_ended(MessageInbox_Owned *ctx, const RxTalkEvent_Owned *ev, MonotonicTimeUs now) {
    const int si = find_recording(ctx, ev->sender_node, ev->session);
    if (si < 0) {
        return;
    }
    const uint8_t s = (uint8_t)si;
    InboxMessageSlot *m = &ctx->slots[s];
    m->info.recording = false;

    uint32_t stored = 0U;
    for (uint32_t i = 0U; i < m->info.frames.count; ++i) {
        stored += (ctx->frame_offset[s][i] != NO_FRAME) ? 1U : 0U;
    }
    if (m->info.frames.count < (uint16_t)UHURA_INBOX_MIN_FRAMES) {
        ctx->discarded_short += 1U; /* Accidental press: no message, no notification */
        free_slot(ctx, s);
        return;
    }
    if (stored < m->info.frames.count) {
        m->info.incomplete = true;
    }
    if (!m->info.opener) {
        return; /* Reply within a running conversation: stored, never a notification */
    }
    InboxPeerState *peer = find_or_add_peer(ctx, m->info.sender);
    if ((peer != NULL) && !peer->unanswered && !peer->waiting) {
        peer->waiting          = true;
        peer->waiting_deadline = (MonotonicTimeUs){
            .us = now.us + ((uint64_t)ctx->config.unanswered_after.ms * 1000U) };
    }
}

/* ---- public ------------------------------------------------------------- */

void MessageInbox_init(MessageInbox_Owned *ctx, MessageInboxConfigParams config) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    for (uint8_t s = 0U; s < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++s) {
        for (uint32_t i = 0U; i < (uint32_t)UHURA_INBOX_MAX_FRAMES; ++i) {
            ctx->frame_offset[s][i] = NO_FRAME;
        }
    }
    ctx->config         = config;
    ctx->is_initialized = true;
}

void MessageInbox_on_rx_event(MessageInbox_Owned *ctx, RxTalkEvent_Owned *event, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(event != NULL);
    if (!event->is_valid) {
        return;
    }
    switch (event->kind) {
        case RX_TALK_EVENT_STARTED: on_started(ctx, event, now); break;
        case RX_TALK_EVENT_FRAME:   on_frame(ctx, event);        break;
        case RX_TALK_EVENT_ENDED:   on_ended(ctx, event, now);   break;
        default:                                                 break;
    }
    *event = (RxTalkEvent_Owned){0}; /* Moved in */
}

static void apply_local_talk(MessageInbox_Owned *ctx, InboxPeerState *p, const LocalTalkParams *params) {
    if (params->phase == LOCAL_TALK_STARTED) {
        p->waiting       = false; /* We answer: nothing is waiting any more */
        p->unanswered    = false;
        p->local_talking = true;
    } else {
        p->local_talking       = false;
        p->has_local_talk      = true;
        p->last_local_talk_end = params->now;
    }
    (void)ctx;
}

void MessageInbox_on_local_talk(MessageInbox_Owned *ctx, LocalTalkParams params) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert((params.targets.count == 0U) || (params.targets.ids != NULL));
    for (uint8_t i = 0U; i < params.targets.count; ++i) {
        InboxPeerState *p = find_or_add_peer(ctx, params.targets.ids[i]);
        if (p != NULL) {
            apply_local_talk(ctx, p, &params);
        }
    }
    if (params.everyone) {
        for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
            if (ctx->peers[i].in_use) {
                apply_local_talk(ctx, &ctx->peers[i], &params);
            }
        }
    }
}

void MessageInbox_tick(MessageInbox_Owned *ctx, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    const uint64_t expiry_us = (uint64_t)ctx->config.heard_expiry.ms * 1000U;
    for (uint8_t i = 0U; (expiry_us > 0U) && (i < (uint8_t)UHURA_INBOX_MAX_MESSAGES); ++i) {
        const InboxMessageSlot *m = &ctx->slots[i];
        if (m->in_use && m->info.heard && !m->info.recording && (now.us >= m->info.started.us) &&
            ((now.us - m->info.started.us) >= expiry_us)) {
            free_slot(ctx, i);
            ctx->expired += 1U;
        }
    }
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
        InboxPeerState *p = &ctx->peers[i];
        if (p->in_use && p->waiting && (now.us >= p->waiting_deadline.us)) {
            p->waiting    = false;
            p->unanswered = true;
        }
    }
}

NODISCARD static const InboxMessageSlot *slot_for(const MessageInbox_Owned *ctx, MessageHandle h);

NODISCARD bool MessageInbox_delete(MessageInbox_Owned *ctx, MessageHandle handle) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (slot_for(ctx, handle) == NULL) {
        return false;
    }
    free_slot(ctx, handle.index);
    ctx->deleted += 1U;
    return true;
}

void MessageInbox_mark_all_seen(MessageInbox_Owned *ctx) {
    assert(ctx != NULL);
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
        ctx->peers[i].waiting    = false;
        ctx->peers[i].unanswered = false;
    }
    for (uint8_t s = 0U; s < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++s) {
        if (ctx->slots[s].in_use && !ctx->slots[s].info.recording) {
            ctx->slots[s].info.heard = true;
        }
    }
}

NODISCARD bool MessageInbox_is_unanswered(const MessageInbox_Owned *ctx, NodeId node) {
    assert(ctx != NULL);
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
        if (ctx->peers[i].in_use && (ctx->peers[i].node.val == node.val)) {
            return ctx->peers[i].unanswered;
        }
    }
    return false;
}

NODISCARD uint8_t MessageInbox_unanswered_count(const MessageInbox_Owned *ctx) {
    assert(ctx != NULL);
    uint8_t n = 0U;
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_PEERS; ++i) {
        n = (uint8_t)(n + ((ctx->peers[i].in_use && ctx->peers[i].unanswered) ? 1U : 0U));
    }
    return n;
}

NODISCARD static bool playable(const InboxMessageSlot *m) {
    return m->in_use && !m->info.recording && m->info.audio_available;
}

NODISCARD bool MessageInbox_next_to_play(const MessageInbox_Owned *ctx, MessageHandle *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    int oldest_unheard = -1;
    int newest         = -1;
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++i) {
        const InboxMessageSlot *m = &ctx->slots[i];
        if (!playable(m)) {
            continue;
        }
        if (!m->info.heard &&
            ((oldest_unheard < 0) || (m->info.started.us < ctx->slots[oldest_unheard].info.started.us))) {
            oldest_unheard = (int)i;
        }
        if ((newest < 0) || (m->info.started.us > ctx->slots[newest].info.started.us)) {
            newest = (int)i;
        }
    }
    const int pick = (oldest_unheard >= 0) ? oldest_unheard : newest;
    if (pick < 0) {
        *out = (MessageHandle){0};
        return false;
    }
    *out = (MessageHandle){ .index = (uint8_t)pick, .generation = ctx->slots[pick].generation };
    return true;
}

NODISCARD static const InboxMessageSlot *slot_for(const MessageInbox_Owned *ctx, MessageHandle h) {
    if (h.index >= (uint8_t)UHURA_INBOX_MAX_MESSAGES) {
        return NULL;
    }
    const InboxMessageSlot *m = &ctx->slots[h.index];
    return (m->in_use && (m->generation == h.generation)) ? m : NULL;
}

void MessageInbox_mark_heard(MessageInbox_Owned *ctx, MessageHandle handle) {
    assert(ctx != NULL);
    if (slot_for(ctx, handle) != NULL) {
        ctx->slots[handle.index].info.heard = true;
    }
}

NODISCARD MessageFrameResult MessageInbox_frame(
    const MessageInbox_Owned *ctx,
    MessageHandle             handle,
    FrameCount                index,
    ByteSlice_Loaned         *out
) {
    assert(ctx != NULL);
    assert(out != NULL);
    *out = (ByteSlice_Loaned){ .data = NULL, .len = 0U };
    const InboxMessageSlot *m = slot_for(ctx, handle);
    if ((m == NULL) || !m->info.audio_available) {
        return MSG_FRAME_GONE;
    }
    if (index.count >= m->info.frames.count) {
        return MSG_FRAME_END;
    }
    const uint32_t off = ctx->frame_offset[handle.index][index.count];
    if (off == NO_FRAME) {
        return MSG_FRAME_MISSING;
    }
    const uint16_t len = (uint16_t)((uint16_t)ctx->pool[off] | (uint16_t)((uint16_t)ctx->pool[off + 1U] << 8));
    assert((len > 0U) && (len <= (uint16_t)UHURA_MAX_OPUS_BYTES));
    *out = (ByteSlice_Loaned){ .data = &ctx->pool[off + FRAME_HEADER_BYTES], .len = len };
    return MSG_FRAME_OK;
}

NODISCARD bool MessageInbox_info(const MessageInbox_Owned *ctx, MessageHandle handle, MessageInfo *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    const InboxMessageSlot *m = slot_for(ctx, handle);
    if (m == NULL) {
        *out = (MessageInfo){0};
        return false;
    }
    *out = m->info;
    return true;
}

/* Rank = number of messages that started earlier (ties: lower slot first) */
NODISCARD static bool earlier(const MessageInbox_Owned *ctx, uint8_t x, uint8_t y) {
    const uint64_t tx = ctx->slots[x].info.started.us;
    const uint64_t ty = ctx->slots[y].info.started.us;
    return (tx < ty) || ((tx == ty) && (x < y));
}

NODISCARD bool MessageInbox_handle_at(const MessageInbox_Owned *ctx, uint8_t index, MessageHandle *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++i) {
        if (!ctx->slots[i].in_use) {
            continue;
        }
        uint8_t rank = 0U;
        for (uint8_t j = 0U; j < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++j) {
            if ((j != i) && ctx->slots[j].in_use && earlier(ctx, j, i)) {
                ++rank;
            }
        }
        if (rank == index) {
            *out = (MessageHandle){ .index = i, .generation = ctx->slots[i].generation };
            return true;
        }
    }
    *out = (MessageHandle){0};
    return false;
}

NODISCARD bool MessageInbox_info_at(const MessageInbox_Owned *ctx, uint8_t index, MessageInfo *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    MessageHandle h;
    if (!MessageInbox_handle_at(ctx, index, &h)) {
        *out = (MessageInfo){0};
        return false;
    }
    *out = ctx->slots[h.index].info;
    return true;
}

NODISCARD uint32_t MessageInbox_pool_used_bytes(const MessageInbox_Owned *ctx) {
    assert(ctx != NULL);
    uint32_t used = 0U;
    for (uint8_t i = 0U; i < (uint8_t)UHURA_INBOX_MAX_MESSAGES; ++i) {
        if (ctx->slots[i].in_use && ctx->slots[i].info.audio_available) {
            used += ctx->slots[i].span_len;
        }
    }
    return used;
}
