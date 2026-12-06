#include "core/message_inbox.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

enum { SEC = 1000000U };

static MessageInbox_Owned g_in; /* ~1.2 MB: static, never on the stack */

static const NodeId k_ma  = { .val = 0xAA01U };
static const NodeId k_zus = { .val = 0xBB02U };

static uint64_t g_now = 1000U;

static MonotonicTimeUs now(void) {
    return (MonotonicTimeUs){ .us = g_now };
}

static void feed(RxTalkEventKind kind, NodeId from, uint32_t session, uint32_t seq, uint16_t len) {
    RxTalkEvent_Owned ev = { .kind = kind, .sender = { .id = 2U }, .sender_node = from,
                             .session = { .id = session }, .seq = { .num = seq }, .is_valid = true };
    if (kind == RX_TALK_EVENT_FRAME) {
        ev.opus_len = len;
        memset(ev.opus, (int)(seq & 0xFFU), len);
    }
    MessageInbox_on_rx_event(&g_in, &ev, now());
}

/* A received talk of `frames` x 20 ms; time advances with it */
static void receive_talk(NodeId from, uint32_t session, uint32_t frames) {
    feed(RX_TALK_EVENT_STARTED, from, session, 0U, 0U);
    for (uint32_t i = 0U; i < frames; ++i) {
        g_now += 20000U;
        feed(RX_TALK_EVENT_FRAME, from, session, i, 80U);
    }
    feed(RX_TALK_EVENT_ENDED, from, session, 0U, 0U);
}

/* We talk `seconds` to one person */
static void local_talk(NodeId to, uint32_t seconds) {
    const NodeId ids[1] = { to };
    MessageInbox_on_local_talk(&g_in, (LocalTalkParams){ .phase = LOCAL_TALK_STARTED,
        .targets = { .ids = ids, .count = 1U }, .now = now() });
    g_now += (uint64_t)seconds * SEC;
    MessageInbox_on_local_talk(&g_in, (LocalTalkParams){ .phase = LOCAL_TALK_ENDED,
        .targets = { .ids = ids, .count = 1U }, .now = now() });
}

static void wait_s(uint32_t seconds) {
    g_now += (uint64_t)seconds * SEC;
    MessageInbox_tick(&g_in, now());
}

int main(void) {
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after    = { .ms = UHURA_INBOX_DEFAULT_UNANSWERED_MS },
        .conversation_window = { .ms = UHURA_INBOX_DEFAULT_CONVERSATION_MS } });

    /* 1. The user's scenario: I talk to Ma, Ma answers, we are done.
     *    The last speaker (Ma) must NOT leave a notification at my box. */
    local_talk(k_ma, 4U);
    wait_s(5U);
    receive_talk(k_ma, 1U, 150U);   /* "...einde bericht" */
    wait_s(600U);                   /* Long after 60 s */
    TEST_CHECK(!MessageInbox_is_unanswered(&g_in, k_ma));
    MessageHandle h;
    TEST_CHECK(MessageInbox_next_to_play(&g_in, &h)); /* ...but it can be played back */
    MessageInfo info;
    TEST_CHECK(MessageInbox_info(&g_in, h, &info) && !info.opener && info.frames.count == 150U);

    /* 2. Ma answers only after 10 minutes: a new conversation that waits for me */
    receive_talk(k_ma, 2U, 100U);
    wait_s(59U);
    TEST_CHECK(!MessageInbox_is_unanswered(&g_in, k_ma));
    wait_s(2U);
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_ma));
    TEST_CHECK(MessageInbox_unanswered_count(&g_in) == 1U);

    /* 3. Answering clears it at the START of my talk */
    const NodeId ma_ids[1] = { k_ma };
    MessageInbox_on_local_talk(&g_in, (LocalTalkParams){ .phase = LOCAL_TALK_STARTED,
        .targets = { .ids = ma_ids, .count = 1U }, .now = now() });
    TEST_CHECK(!MessageInbox_is_unanswered(&g_in, k_ma));
    MessageInbox_on_local_talk(&g_in, (LocalTalkParams){ .phase = LOCAL_TALK_ENDED,
        .targets = { .ids = ma_ids, .count = 1U }, .now = now() });

    /* 4. Zus: "hallo?" ... "ben je er?" while I am away: both open, one notification */
    receive_talk(k_zus, 10U, 50U);
    wait_s(30U);
    receive_talk(k_zus, 11U, 50U);
    wait_s(31U);
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_zus));
    TEST_CHECK(!MessageInbox_is_unanswered(&g_in, k_ma)); /* Per person */

    /* 5. Hearing it live and answering within 60 s: never a notification */
    local_talk(k_zus, 2U); /* clears zus */
    wait_s(300U);          /* conversation window over */
    receive_talk(k_zus, 12U, 40U);
    wait_s(20U);
    local_talk(k_zus, 3U); /* answer within 60 s */
    wait_s(120U);
    TEST_CHECK(!MessageInbox_is_unanswered(&g_in, k_zus));

    /* 6. All-Call answer counts for everyone */
    wait_s(300U);
    receive_talk(k_ma, 3U, 40U);
    receive_talk(k_zus, 13U, 40U);
    wait_s(61U);
    TEST_CHECK(MessageInbox_unanswered_count(&g_in) == 2U);
    MessageInbox_on_local_talk(&g_in, (LocalTalkParams){ .phase = LOCAL_TALK_STARTED,
        .targets = { .ids = NULL, .count = 0U }, .everyone = true, .now = now() });
    TEST_CHECK(MessageInbox_unanswered_count(&g_in) == 0U);
    MessageInbox_on_local_talk(&g_in, (LocalTalkParams){ .phase = LOCAL_TALK_ENDED,
        .targets = { .ids = NULL, .count = 0U }, .everyone = true, .now = now() });

    /* 7. Accidental press (< 0.4 s): not kept, no notification */
    wait_s(300U);
    const uint32_t short_before = g_in.discarded_short;
    receive_talk(k_zus, 14U, 10U);
    wait_s(61U);
    TEST_CHECK(!MessageInbox_is_unanswered(&g_in, k_zus));
    TEST_CHECK(g_in.discarded_short == short_before + 1U);

    /* 8. "Alles gezien" clears everything and marks all heard */
    receive_talk(k_zus, 15U, 40U);
    wait_s(61U);
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_zus));
    MessageInbox_mark_all_seen(&g_in);
    TEST_CHECK(MessageInbox_unanswered_count(&g_in) == 0U);

    /* 9. Playback: frames by sequence, gaps reported, end, heard order */
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U } });
    feed(RX_TALK_EVENT_STARTED, k_ma, 20U, 0U, 0U);
    for (uint32_t i = 0U; i < 30U; ++i) {
        const uint32_t seq = (i == 5U) ? 6U : ((i == 6U) ? 5U : i); /* swapped pair */
        if (seq != 9U) {                                             /* seq 9 lost */
            feed(RX_TALK_EVENT_FRAME, k_ma, 20U, seq, (uint16_t)(10U + seq));
        }
        if (i > 3U) {
            feed(RX_TALK_EVENT_FRAME, k_ma, 20U, 3U, 99U);            /* duplicate ignored */
        }
    }
    feed(RX_TALK_EVENT_ENDED, k_ma, 20U, 0U, 0U);
    TEST_CHECK(MessageInbox_next_to_play(&g_in, &h));
    TEST_CHECK(MessageInbox_info(&g_in, h, &info) && info.frames.count == 30U && info.incomplete);
    ByteSlice_Loaned f;
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 5U }, &f) == MSG_FRAME_OK);
    TEST_CHECK(f.len == 15U && f.data[0] == 5U);
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 6U }, &f) == MSG_FRAME_OK && f.len == 16U);
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 3U }, &f) == MSG_FRAME_OK && f.len == 13U);
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 9U }, &f) == MSG_FRAME_MISSING);
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 30U }, &f) == MSG_FRAME_END);
    MessageInbox_mark_heard(&g_in, h);
    MessageHandle h2;
    TEST_CHECK(MessageInbox_next_to_play(&g_in, &h2) && h2.index == h.index); /* replay newest */

    /* 10. Oldest unheard first */
    g_now += SEC;
    receive_talk(k_zus, 21U, 30U);
    g_now += SEC;
    receive_talk(k_ma, 22U, 30U);
    TEST_CHECK(MessageInbox_next_to_play(&g_in, &h2));
    TEST_CHECK(MessageInbox_info(&g_in, h2, &info) && info.sender.val == k_zus.val);

    /* 11. Bounded: the 11th message pushes the oldest out; the notification stays */
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U } });
    receive_talk(k_zus, 30U, 40U);
    wait_s(61U);
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_zus));
    for (uint32_t m = 0U; m < (uint32_t)UHURA_INBOX_MAX_MESSAGES; ++m) {
        g_now += SEC;
        receive_talk(k_ma, 40U + m, 25U);
    }
    TEST_CHECK(MessageInbox_info_at(&g_in, 0U, &info) && info.sender.val == k_ma.val); /* zus' audio gone */
    TEST_CHECK(!MessageInbox_info_at(&g_in, (uint8_t)UHURA_INBOX_MAX_MESSAGES, &info));
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_zus));                               /* LED stays */

    /* 12. Ring overwrite: big frames wrap the 1 MB pool; old audio is dropped, never read half */
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U } });
    for (uint32_t m = 0U; m < 6U; ++m) {
        feed(RX_TALK_EVENT_STARTED, k_ma, 50U + m, 0U, 0U);
        for (uint32_t i = 0U; i < 1000U; ++i) {                 /* 1000 x 258 B = 258 KB */
            feed(RX_TALK_EVENT_FRAME, k_ma, 50U + m, i, (uint16_t)UHURA_MAX_OPUS_BYTES);
        }
        feed(RX_TALK_EVENT_ENDED, k_ma, 50U + m, 0U, 0U);
        g_now += SEC;
    }
    uint32_t with_audio = 0U;
    for (uint8_t i = 0U; MessageInbox_info_at(&g_in, i, &info); ++i) {
        with_audio += info.audio_available ? 1U : 0U;
    }
    /* 4 x 258 KB fit in 1 MB: messages 5 and 6 overwrote messages 1 and 2 */
    TEST_CHECK(with_audio == 4U);
    TEST_CHECK(MessageInbox_info_at(&g_in, 0U, &info) && !info.audio_available && info.session.id == 50U);
    TEST_CHECK(MessageInbox_info_at(&g_in, 2U, &info) && info.audio_available && info.session.id == 52U);
    TEST_CHECK(MessageInbox_pool_used_bytes(&g_in) <= (uint32_t)UHURA_INBOX_POOL_BYTES);
    TEST_CHECK(g_in.evicted_audio == 2U);
    TEST_CHECK(MessageInbox_next_to_play(&g_in, &h));
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 999U }, &f) == MSG_FRAME_OK);
    TEST_CHECK(f.len == (size_t)UHURA_MAX_OPUS_BYTES && f.data[0] == (uint8_t)(999U & 0xFFU));

    /* 13. Configurable times (local setting, not protocol): 10 s / 30 s */
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 10000U }, .conversation_window = { .ms = 30000U } });
    local_talk(k_ma, 2U);
    wait_s(31U);                     /* conversation over after 30 s */
    receive_talk(k_ma, 60U, 40U);
    wait_s(11U);
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_ma));

    /* 14. Delete: removed at once, audio bytes ZERO, "unanswered" stays (not an answer) */
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U },
        .heard_expiry = { .ms = UHURA_INBOX_DEFAULT_HEARD_EXPIRY_MS } });
    receive_talk(k_zus, 70U, 40U);
    wait_s(61U);
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_zus));
    TEST_CHECK(MessageInbox_handle_at(&g_in, 0U, &h));
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 7U }, &f) == MSG_FRAME_OK);
    const uint8_t *bytes = f.data;          /* points into the pool */
    const size_t   blen  = f.len;
    TEST_CHECK(bytes[0] == 7U);             /* frame content (memset to seq) */
    TEST_CHECK(MessageInbox_delete(&g_in, h));
    TEST_CHECK(!MessageInbox_delete(&g_in, h)); /* already gone */
    for (size_t i = 0U; i < blen; ++i) {
        TEST_CHECK(bytes[i] == 0U);         /* privacy: speech overwritten */
    }
    TEST_CHECK(bytes[-1] == 0U && bytes[-2] == 0U); /* length header too */
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 7U }, &f) == MSG_FRAME_GONE);
    TEST_CHECK(!MessageInbox_info_at(&g_in, 0U, &info));
    TEST_CHECK(MessageInbox_is_unanswered(&g_in, k_zus));
    TEST_CHECK(g_in.deleted == 1U);

    /* 15. Expiry: HEARD messages go after 24 h (since reception), unheard ones stay */
    receive_talk(k_zus, 71U, 40U);              /* will be heard */
    receive_talk(k_ma, 72U, 40U);               /* stays unheard */
    TEST_CHECK(MessageInbox_handle_at(&g_in, 0U, &h));
    MessageInbox_mark_heard(&g_in, h);
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 3U }, &f) == MSG_FRAME_OK);
    bytes = f.data;
    wait_s((86400U) - 10U);
    TEST_CHECK(MessageInbox_info_at(&g_in, 1U, &info));  /* both still there */
    wait_s(11U);
    TEST_CHECK(MessageInbox_info_at(&g_in, 0U, &info) && info.sender.val == k_ma.val);
    TEST_CHECK(!MessageInbox_info_at(&g_in, 1U, &info));
    TEST_CHECK(bytes[0] == 0U && g_in.expired == 1U);
    wait_s(86400U * 3U);
    TEST_CHECK(MessageInbox_info_at(&g_in, 0U, &info) && !info.heard); /* unheard never expires */

    /* 16. Pushed out by the 11th message: its bytes are wiped as well */
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U } });
    receive_talk(k_zus, 80U, 25U);
    TEST_CHECK(MessageInbox_handle_at(&g_in, 0U, &h));
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 2U }, &f) == MSG_FRAME_OK);
    bytes = f.data;
    TEST_CHECK(bytes[0] == 2U);
    for (uint32_t m = 0U; m < (uint32_t)UHURA_INBOX_MAX_MESSAGES; ++m) {
        g_now += SEC;
        receive_talk(k_ma, 90U + m, 25U);
    }
    TEST_CHECK(MessageInbox_frame(&g_in, h, (FrameCount){ .count = 2U }, &f) == MSG_FRAME_GONE);
    /* 11 x 25 x 82 B = 22 KB of a 1 MB ring: that place was NOT reused, so zero */
    TEST_CHECK(MessageInbox_pool_used_bytes(&g_in) < 64U * 1024U);
    for (size_t i = 0U; i < 80U; ++i) {
        TEST_CHECK(bytes[i] == 0U);
    }

    (void)printf("test_message_inbox: all checks passed\n");
    return 0;
}
