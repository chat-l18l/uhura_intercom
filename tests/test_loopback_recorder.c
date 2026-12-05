#include "core/loopback_recorder.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static LoopbackRecorder_Owned g_rec; /* ~192 KB: static, not on the stack */

static PcmFrame_Owned numbered_frame(int16_t n) {
    PcmFrame_Owned f;
    PcmFrame_init_silence(&f);
    f.samples[0] = n;
    f.samples[UHURA_SAMPLES_PER_FRAME - 1U] = (int16_t)-n;
    return f;
}

int main(void) {
    LoopbackRecorder_init(&g_rec);
    TEST_CHECK(LoopbackRecorder_state(&g_rec) == RECORDER_IDLE);

    /* 1. Frames are ignored unless recording */
    PcmFrame_Owned f = numbered_frame(1);
    TEST_CHECK(LoopbackRecorder_push_capture(&g_rec, &f, PTT_PRESSED) == RECORDER_EVENT_IGNORED);
    TEST_CHECK(f.is_valid);

    /* 2. Release before any frame -> EMPTY, back to IDLE */
    TEST_CHECK(LoopbackRecorder_start(&g_rec));
    TEST_CHECK(!LoopbackRecorder_start(&g_rec)); /* busy */
    TEST_CHECK(LoopbackRecorder_push_capture(&g_rec, &f, PTT_RELEASED) == RECORDER_EVENT_EMPTY);
    TEST_CHECK(LoopbackRecorder_state(&g_rec) == RECORDER_IDLE);

    /* 3. Hold for 10 frames, release: stops at once, frame offered on release not stored */
    TEST_CHECK(LoopbackRecorder_start(&g_rec));
    for (int16_t n = 1; n <= 10; ++n) {
        PcmFrame_Owned in = numbered_frame(n);
        TEST_CHECK(LoopbackRecorder_push_capture(&g_rec, &in, PTT_PRESSED) == RECORDER_EVENT_NONE);
        TEST_CHECK(!in.is_valid); /* moved */
    }
    PcmFrame_Owned last = numbered_frame(99);
    TEST_CHECK(LoopbackRecorder_push_capture(&g_rec, &last, PTT_RELEASED) == RECORDER_EVENT_STOPPED_RELEASE);
    TEST_CHECK(last.is_valid); /* not consumed */
    TEST_CHECK(LoopbackRecorder_recorded(&g_rec).count == 10U);
    TEST_CHECK(LoopbackRecorder_state(&g_rec) == RECORDER_PLAYING);

    /* 4. Further captures are ignored while playing (mic is closed) */
    PcmFrame_Owned late = numbered_frame(50);
    TEST_CHECK(LoopbackRecorder_push_capture(&g_rec, &late, PTT_PRESSED) == RECORDER_EVENT_IGNORED);

    /* 5. In-place edit through a loan, then playback exactly once, in order */
    PcmMonoSliceMut_Loaned m = LoopbackRecorder_loan_frame_mut(&g_rec, (RecorderFrameIndex){ .index = 2U });
    m.samples[1] = 1234;
    for (int16_t n = 1; n <= 10; ++n) {
        PcmFrame_Owned out = {0};
        TEST_CHECK(LoopbackRecorder_pop_playback(&g_rec, &out));
        TEST_CHECK(out.is_valid);
        TEST_CHECK(out.samples[0] == n);
        TEST_CHECK(out.samples[UHURA_SAMPLES_PER_FRAME - 1U] == (int16_t)-n);
        if (n == 3) {
            TEST_CHECK(out.samples[1] == 1234);
        }
    }
    PcmFrame_Owned none = {0};
    TEST_CHECK(!LoopbackRecorder_pop_playback(&g_rec, &none));
    TEST_CHECK(LoopbackRecorder_state(&g_rec) == RECORDER_IDLE);

    /* 6. Holding forever stops at exactly 2.0 s (100 frames) */
    TEST_CHECK(LoopbackRecorder_start(&g_rec));
    uint32_t stored = 0U;
    RecorderEvent ev = RECORDER_EVENT_NONE;
    for (uint32_t i = 0U; i < 500U && ev == RECORDER_EVENT_NONE; ++i) {
        PcmFrame_Owned in = numbered_frame((int16_t)i);
        ev = LoopbackRecorder_push_capture(&g_rec, &in, PTT_PRESSED);
        ++stored;
    }
    TEST_CHECK(ev == RECORDER_EVENT_STOPPED_FULL);
    TEST_CHECK(stored == UHURA_LOOPBACK_MAX_FRAMES);
    TEST_CHECK(LoopbackRecorder_recorded(&g_rec).count == UHURA_LOOPBACK_MAX_FRAMES);
    uint32_t played = 0U;
    PcmFrame_Owned out = {0};
    while (LoopbackRecorder_pop_playback(&g_rec, &out) && played < 1000U) {
        ++played;
    }
    TEST_CHECK(played == UHURA_LOOPBACK_MAX_FRAMES);

    (void)printf("test_loopback_recorder: all checks passed\n");
    return 0;
}
