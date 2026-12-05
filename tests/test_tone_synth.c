#include "core/tone_synth.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

enum {
    TONE_FRAMES     = 50U,     /* 1.0 s */
    TONE_SAMPLES    = TONE_FRAMES * UHURA_SAMPLES_PER_FRAME,
    FADE_SAMPLES    = 240U,    /* 5 ms @ 48 kHz */
    PEAK            = 16384    /* -6 dBFS */
};

static int16_t g_capture[TONE_SAMPLES + UHURA_SAMPLES_PER_FRAME];

static int32_t abs32(int32_t v) {
    return (v < 0) ? -v : v;
}

static ToneParams tone_440(void) {
    return (ToneParams){
        .freq     = { .hz = 440U },
        .duration = { .ms = 1000U },
        .fade     = { .ms = 5U },
        .peak     = { .q15 = (uint16_t)PEAK }
    };
}

int main(void) {
    ToneSynth_Owned synth;
    ToneSynth_init(&synth);
    TEST_CHECK(!ToneSynth_is_active(&synth));

    /* 1. Parameter validation: every invalid request leaves the synth silent */
    ToneParams bad = tone_440();
    bad.freq.hz = 0U;
    TEST_CHECK(ToneSynth_start(&synth, bad) == TONE_SYNTH_ERR_FREQ);
    bad = tone_440();
    bad.freq.hz = (uint16_t)(TONE_SYNTH_MAX_FREQ_HZ + 1U);
    TEST_CHECK(ToneSynth_start(&synth, bad) == TONE_SYNTH_ERR_FREQ);
    bad = tone_440();
    bad.duration.ms = 0U;
    TEST_CHECK(ToneSynth_start(&synth, bad) == TONE_SYNTH_ERR_DURATION);
    bad = tone_440();
    bad.duration.ms = TONE_SYNTH_MAX_DURATION_MS + 1U;
    TEST_CHECK(ToneSynth_start(&synth, bad) == TONE_SYNTH_ERR_DURATION);
    bad = tone_440();
    bad.duration.ms = 8U; /* 2 x 5 ms fade does not fit in 8 ms */
    TEST_CHECK(ToneSynth_start(&synth, bad) == TONE_SYNTH_ERR_FADE);
    bad = tone_440();
    bad.peak.q15 = 40000U;
    TEST_CHECK(ToneSynth_start(&synth, bad) == TONE_SYNTH_ERR_LEVEL);
    TEST_CHECK(!ToneSynth_is_active(&synth));

    /* 2. Render 1.0 s 440 Hz as 50 frames + 1 trailing frame */
    TEST_CHECK(ToneSynth_start(&synth, tone_440()) == TONE_SYNTH_OK);
    for (uint32_t f = 0U; f < TONE_FRAMES + 1U; ++f) {
        const bool active = ToneSynth_render(&synth, (PcmMonoSliceMut_Loaned){
            .samples = &g_capture[f * UHURA_SAMPLES_PER_FRAME],
            .frames  = { .count = (uint16_t)UHURA_SAMPLES_PER_FRAME }
        });
        TEST_CHECK(active == (f + 1U < TONE_FRAMES));
    }
    TEST_CHECK(!ToneSynth_is_active(&synth));

    /* 3. Exact silence after the tone */
    for (uint32_t i = TONE_SAMPLES; i < TONE_SAMPLES + UHURA_SAMPLES_PER_FRAME; ++i) {
        TEST_CHECK(g_capture[i] == 0);
    }

    /* 4. Pop-free edges: starts at 0 and both fades are bounded by the envelope */
    TEST_CHECK(g_capture[0] == 0);
    for (uint32_t n = 0U; n < FADE_SAMPLES; ++n) {
        const int32_t limit = (PEAK * (int32_t)n) / (int32_t)FADE_SAMPLES + 1;
        TEST_CHECK(abs32(g_capture[n]) <= limit);
        const uint32_t from_end = FADE_SAMPLES - n; /* samples before the end */
        const int32_t limit_end = (PEAK * (int32_t)from_end) / (int32_t)FADE_SAMPLES + 1;
        TEST_CHECK(abs32(g_capture[TONE_SAMPLES - from_end]) <= limit_end);
    }
    TEST_CHECK(abs32(g_capture[TONE_SAMPLES - 1U]) <= (PEAK / (int32_t)FADE_SAMPLES) + 1);

    /* 5. Level: never above peak, and reaches near peak in the steady part */
    int32_t max_abs = 0;
    for (uint32_t i = 0U; i < TONE_SAMPLES; ++i) {
        const int32_t a = abs32(g_capture[i]);
        TEST_CHECK(a <= PEAK);
        if (a > max_abs) {
            max_abs = a;
        }
    }
    TEST_CHECK(max_abs >= (PEAK * 99) / 100);

    /* 6. Frequency: 440 Hz -> 880 zero crossings per second (phase continuous across frames) */
    uint32_t crossings = 0U;
    for (uint32_t i = 1U; i < TONE_SAMPLES; ++i) {
        if ((g_capture[i - 1U] < 0 && g_capture[i] >= 0) ||
            (g_capture[i - 1U] >= 0 && g_capture[i] < 0)) {
            ++crossings;
        }
    }
    TEST_CHECK(crossings >= 878U && crossings <= 882U);

    /* 7. Determinism: a restart reproduces the identical first frame */
    int16_t again[UHURA_SAMPLES_PER_FRAME];
    TEST_CHECK(ToneSynth_start(&synth, tone_440()) == TONE_SYNTH_OK);
    TEST_CHECK(ToneSynth_render(&synth, (PcmMonoSliceMut_Loaned){
        .samples = again, .frames = { .count = (uint16_t)UHURA_SAMPLES_PER_FRAME } }));
    for (uint32_t i = 0U; i < UHURA_SAMPLES_PER_FRAME; ++i) {
        TEST_CHECK(again[i] == g_capture[i]);
    }

    (void)printf("test_tone_synth: all checks passed (%u zero crossings, peak %d)\n",
                 (unsigned)crossings, (int)max_abs);
    return 0;
}
