#include "core/jitter_buffer.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static EncodedFrame_Owned make_dummy_frame(TalkSessionId session, SeqNum seq, uint8_t tag) {
    EncodedFrame_Owned f = {0};
    f.bytes[0] = tag;
    f.len      = 4U;
    f.session  = session;
    f.seq      = seq;
    f.is_valid = true;
    return f;
}

int main(void) {
    JitterBuffer_Owned jb;
    JitterBuffer_init(&jb, (JitterConfigParams){
        .target_prefetch = { .count = 2U },
        .max_plc_frames  = { .count = 3U }
    });

    const TalkSessionId sess1 = { .id = 10U };

    /* 1. Out-of-order arrival: seq 0, then seq 2, then seq 1 */
    EncodedFrame_Owned f0 = make_dummy_frame(sess1, (SeqNum){ .num = 0U }, 0xA0U);
    EncodedFrame_Owned f2 = make_dummy_frame(sess1, (SeqNum){ .num = 2U }, 0xA2U);
    EncodedFrame_Owned f1 = make_dummy_frame(sess1, (SeqNum){ .num = 1U }, 0xA1U);

    TEST_CHECK(JitterBuffer_push_move(&jb, &f0) == JITTER_PUSH_STORED);
    TEST_CHECK(!f0.is_valid);
    TEST_CHECK(JitterBuffer_push_move(&jb, &f2) == JITTER_PUSH_STORED);
    TEST_CHECK(JitterBuffer_push_move(&jb, &f1) == JITTER_PUSH_STORED);

    /* Pop 0, 1, 2 in exact order */
    EncodedFrame_Owned out = {0};
    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_FRAME);
    TEST_CHECK(out.seq.num == 0U && out.bytes[0] == 0xA0U);

    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_FRAME);
    TEST_CHECK(out.seq.num == 1U && out.bytes[0] == 0xA1U);

    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_FRAME);
    TEST_CHECK(out.seq.num == 2U && out.bytes[0] == 0xA2U);

    /* 2. Packet 3 lost, Packet 4 present -> must return JITTER_POP_FEC_NEXT then JITTER_POP_FRAME */
    EncodedFrame_Owned f4 = make_dummy_frame(sess1, (SeqNum){ .num = 4U }, 0xA4U);
    TEST_CHECK(JitterBuffer_push_move(&jb, &f4) == JITTER_PUSH_STORED);

    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_FEC_NEXT);
    TEST_CHECK(out.seq.num == 4U && out.bytes[0] == 0xA4U);

    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_FRAME);
    TEST_CHECK(out.seq.num == 4U && out.bytes[0] == 0xA4U);

    /* 3. Total loss: max_plc_frames = 3 -> 3x PLC then IDLE */
    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_MISSING_PLC);
    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_MISSING_PLC);
    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_MISSING_PLC);
    TEST_CHECK(JitterBuffer_pop_frame(&jb, &out) == JITTER_POP_SILENCE_IDLE);
    TEST_CHECK(!JitterBuffer_is_active(&jb));

    /* 4. Wi-Fi Burst Stall Recovery:
     *    Buffer drains to 0, emits 2x PLC during a 40 ms Wi-Fi stall WITHOUT advancing
     *    next_play_seq, then accepts ALL 4 delayed burst packets (0 dropped!) and restores
     *    its full 80 ms (4-frame) cushion! */
    JitterBuffer_Owned jb_wifi;
    JitterBuffer_init(&jb_wifi, (JitterConfigParams){
        .target_prefetch = { .count = (uint16_t)UHURA_DEFAULT_PREFETCH_SLOTS },
        .max_plc_frames  = { .count = (uint16_t)UHURA_MAX_CONSECUTIVE_PLC }
    });
    const TalkSessionId sess2 = { .id = 20U };
    for (uint32_t s = 0U; s < 4U; ++s) {
        EncodedFrame_Owned fr = make_dummy_frame(sess2, (SeqNum){ .num = s }, (uint8_t)(0xB0U + s));
        TEST_CHECK(JitterBuffer_push_move(&jb_wifi, &fr) == JITTER_PUSH_STORED);
    }
    for (uint32_t s = 0U; s < 4U; ++s) {
        TEST_CHECK(JitterBuffer_pop_frame(&jb_wifi, &out) == JITTER_POP_FRAME);
        TEST_CHECK(out.seq.num == s);
    }
    /* Buffer is now at 0; simulate 40 ms Wi-Fi radio stall (2x 20 ms ticks) */
    TEST_CHECK(JitterBuffer_pop_frame(&jb_wifi, &out) == JITTER_POP_MISSING_PLC);
    TEST_CHECK(JitterBuffer_pop_frame(&jb_wifi, &out) == JITTER_POP_MISSING_PLC);

    /* Delayed 4-packet Wi-Fi burst (seq 4, 5, 6, 7) arrives all at once -> ZERO dropped! */
    for (uint32_t s = 4U; s < 8U; ++s) {
        EncodedFrame_Owned fr = make_dummy_frame(sess2, (SeqNum){ .num = s }, (uint8_t)(0xB0U + s));
        TEST_CHECK(JitterBuffer_push_move(&jb_wifi, &fr) == JITTER_PUSH_STORED);
    }
    TEST_CHECK(jb_wifi.occupied_count.count == 4U);
    TEST_CHECK(JitterBuffer_pop_frame(&jb_wifi, &out) == JITTER_POP_FRAME);
    TEST_CHECK(out.seq.num == 4U);
    TEST_CHECK(jb_wifi.occupied_count.count == 3U); /* 60 ms reserve cushion restored! */

    /* 5. High-Water Drift-Guard: >10 queued frames gently skips 1 oldest frame */
    for (uint32_t s = 8U; s < 18U; ++s) {
        EncodedFrame_Owned fr = make_dummy_frame(sess2, (SeqNum){ .num = s }, 0xCCU);
        TEST_CHECK(JitterBuffer_push_move(&jb_wifi, &fr) == JITTER_PUSH_STORED);
    }
    /* Span was 5..17 (13 frames > high_water 10) -> skips seq 5 and plays seq 6 */
    TEST_CHECK(JitterBuffer_pop_frame(&jb_wifi, &out) == JITTER_POP_FRAME);
    TEST_CHECK(out.seq.num == 6U);

    return 0;
}
