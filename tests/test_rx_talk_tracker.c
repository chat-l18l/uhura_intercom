#include "core/rx_talk_tracker.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static RxTalkTracker_Owned g_t;

static RxTalkHeaderParams hdr(uint8_t sender, uint32_t session, bool care, uint64_t now_us) {
    return (RxTalkHeaderParams){ .sender = { .id = sender }, .sender_node = { .val = 0x1000U + sender },
                                 .session = { .id = session }, .care_flag = care, .all_call = false,
                                 .now = { .us = now_us } };
}

static void audio(uint8_t sender, uint32_t session, bool care, uint32_t seq, uint64_t now_us) {
    const uint8_t opus[3] = { (uint8_t)seq, 0xAAU, 0x55U };
    RxTalkTracker_on_audio(&g_t, (RxTalkAudioParams){
        .header = hdr(sender, session, care, now_us), .seq = { .num = seq },
        .opus = { .data = opus, .len = sizeof(opus) } });
}

static uint32_t drain(RxTalkEventKind kind, uint32_t *total) {
    RxTalkEvent_Owned ev;
    uint32_t n = 0U;
    *total = 0U;
    while (RxTalkTracker_pop(&g_t, &ev)) {
        ++*total;
        n += (ev.kind == kind) ? 1U : 0U;
    }
    return n;
}

int main(void) {
    RxTalkTracker_init(&g_t);
    RxTalkEvent_Owned ev;
    uint32_t total = 0U;

    /* 1. Normal talk: STARTED, frames in order with an Opus copy, ENDED */
    RxTalkTracker_on_talk_start(&g_t, hdr(2U, 7U, false, 1000U));
    RxTalkTracker_on_talk_start(&g_t, hdr(2U, 7U, false, 1100U)); /* repeated: ignored */
    audio(2U, 7U, false, 0U, 20000U);
    audio(2U, 7U, false, 1U, 40000U);
    RxTalkTracker_on_talk_end(&g_t, hdr(2U, 7U, false, 60000U));
    RxTalkTracker_on_talk_end(&g_t, hdr(2U, 7U, false, 60100U));  /* repeated: ignored */
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_STARTED);
    TEST_CHECK(ev.sender.id == 2U && ev.sender_node.val == 0x1002U && ev.session.id == 7U);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_FRAME && ev.seq.num == 0U);
    TEST_CHECK(ev.opus_len == 3U && ev.opus[1] == 0xAAU);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_FRAME && ev.seq.num == 1U);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_ENDED);
    TEST_CHECK(ev.end_reason == RX_TALK_END_NORMAL);
    TEST_CHECK(!RxTalkTracker_pop(&g_t, &ev));

    /* 2. Rule 1: Care talk produces no event at all */
    RxTalkTracker_on_talk_start(&g_t, hdr(2U, 8U, true, 100000U));
    audio(2U, 8U, true, 0U, 120000U);
    RxTalkTracker_on_talk_end(&g_t, hdr(2U, 8U, true, 140000U));
    TEST_CHECK(!RxTalkTracker_pop(&g_t, &ev));

    /* 3. Care-Listen window audio: no TALK_START, reuses the closed session 7 */
    for (uint32_t s = 0U; s < 50U; ++s) {
        audio(2U, 7U, false, s, 200000U + (s * 20000U));
    }
    TEST_CHECK(drain(RX_TALK_EVENT_FRAME, &total) == 0U && total == 0U);

    /* 4. Defence in depth: we start a Care call to #3 while its TALK_END was lost */
    RxTalkTracker_on_talk_start(&g_t, hdr(3U, 1U, false, 2000000U));
    audio(3U, 1U, false, 0U, 2020000U);
    RxTalkTracker_on_local_care_call(&g_t, (TargetPeerMask){ .bits = 0x0004U }); /* station 3 */
    audio(3U, 1U, false, 1U, 2500000U); /* Ma's knocking, same old session: must NOT appear */
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_STARTED);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_FRAME);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_ENDED);
    TEST_CHECK(ev.end_reason == RX_TALK_END_CARE);
    TEST_CHECK(!RxTalkTracker_pop(&g_t, &ev));

    /* 5. Lost TALK_END: closed after 2 s idle, later audio of that session ignored */
    RxTalkTracker_on_talk_start(&g_t, hdr(4U, 9U, false, 5000000U));
    audio(4U, 9U, false, 0U, 5020000U);
    RxTalkTracker_tick(&g_t, (MonotonicTimeUs){ .us = 5020000U + 1999999U });
    TEST_CHECK(drain(RX_TALK_EVENT_ENDED, &total) == 0U && total == 2U);
    RxTalkTracker_tick(&g_t, (MonotonicTimeUs){ .us = 5020000U + 2000001U });
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_ENDED);
    TEST_CHECK(ev.end_reason == RX_TALK_END_IDLE);
    audio(4U, 9U, false, 1U, 7100000U);
    TEST_CHECK(!RxTalkTracker_pop(&g_t, &ev));

    /* 6. New session replaces an open one of the same sender */
    RxTalkTracker_on_talk_start(&g_t, hdr(5U, 1U, false, 8000000U));
    RxTalkTracker_on_talk_start(&g_t, hdr(5U, 2U, false, 8100000U));
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_STARTED && ev.session.id == 1U);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_ENDED);
    TEST_CHECK(ev.end_reason == RX_TALK_END_REPLACED && ev.session.id == 1U);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_STARTED && ev.session.id == 2U);

    /* 7. Bounded: a full queue drops and counts, never overwrites */
    for (uint32_t s = 0U; s < (uint32_t)UHURA_RX_EVENT_CAPACITY + 5U; ++s) {
        audio(5U, 2U, false, s, 8200000U + s);
    }
    TEST_CHECK(g_t.count == (uint16_t)UHURA_RX_EVENT_CAPACITY);
    TEST_CHECK(g_t.dropped_events == 5U);
    TEST_CHECK(RxTalkTracker_pop(&g_t, &ev) && ev.kind == RX_TALK_EVENT_FRAME && ev.seq.num == 0U);

    (void)printf("test_rx_talk_tracker: all checks passed\n");
    return 0;
}
