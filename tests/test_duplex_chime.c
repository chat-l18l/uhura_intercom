#include "core/duplex_gate.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

enum {
    CALL_CHIME_SAMPLES = 6720U, /* 140 ms incoming-call chime */
    FADE_SAMPLES       = 240U,  /* 5 ms */
    CHIME_PEAK         = 4800,  /* SINE_TABLE_64 amplitude */
    CAPTURE_FRAMES     = 9U     /* 180 ms > 140 ms chime */
};

static int16_t g_out[CAPTURE_FRAMES * UHURA_SAMPLES_PER_FRAME];

static int32_t abs32(int32_t v) {
    return (v < 0) ? -v : v;
}

int main(void) {
    static const int16_t silence[UHURA_SAMPLES_PER_FRAME] = {0};
    int16_t mic_out[UHURA_SAMPLES_PER_FRAME];

    DuplexGate_Owned gate;
    DuplexGate_init(&gate, (DuplexGateConfigParams){
        .hangover_frames = { .count = 2U },
        .chime_mode      = CHIME_ENABLED
    });
    TEST_CHECK(!DuplexGate_is_chime_active(&gate));

    DuplexGate_trigger_incoming_chime(&gate);
    TEST_CHECK(DuplexGate_is_chime_active(&gate));

    for (uint32_t f = 0U; f < CAPTURE_FRAMES; ++f) {
        const bool tx = DuplexGate_process_frame(&gate, (DuplexAudioFrameParams){
            .far_end_speaker_in = { .samples = silence, .frames = { .count = UHURA_SAMPLES_PER_FRAME } },
            .near_end_mic_in    = { .samples = silence, .frames = { .count = UHURA_SAMPLES_PER_FRAME } },
            .speaker_out        = { .samples = &g_out[f * UHURA_SAMPLES_PER_FRAME],
                                    .frames  = { .count = UHURA_SAMPLES_PER_FRAME } },
            .tx_mic_out         = { .samples = mic_out, .frames = { .count = UHURA_SAMPLES_PER_FRAME } }
        });
        TEST_CHECK(!tx); /* A chime never opens the microphone */
    }
    TEST_CHECK(!DuplexGate_is_chime_active(&gate));

    /* 1. Pop-free start: first sample is 0 and the attack follows the 5 ms ramp */
    TEST_CHECK(g_out[0] == 0);
    for (uint32_t n = 0U; n < FADE_SAMPLES; ++n) {
        const int32_t limit = (CHIME_PEAK * (int32_t)n) / (int32_t)FADE_SAMPLES + 1;
        TEST_CHECK(abs32(g_out[n]) <= limit);
    }

    /* 2. Click-free end: the release follows the ramp down to (almost) zero */
    for (uint32_t k = 1U; k <= FADE_SAMPLES; ++k) {
        const uint32_t n     = CALL_CHIME_SAMPLES - k; /* k = samples left incl. this one */
        const int32_t  limit = (CHIME_PEAK * (int32_t)k) / (int32_t)FADE_SAMPLES + 1;
        TEST_CHECK(abs32(g_out[n]) <= limit);
    }
    TEST_CHECK(abs32(g_out[CALL_CHIME_SAMPLES - 1U]) <= (CHIME_PEAK / (int32_t)FADE_SAMPLES) + 1);

    /* 3. Full level in the steady part, never above the table peak */
    int32_t max_abs = 0;
    for (uint32_t n = 0U; n < CALL_CHIME_SAMPLES; ++n) {
        const int32_t a = abs32(g_out[n]);
        TEST_CHECK(a <= CHIME_PEAK);
        if (a > max_abs) {
            max_abs = a;
        }
    }
    TEST_CHECK(max_abs >= (CHIME_PEAK * 95) / 100);

    /* 4. Exact silence after the chime */
    for (uint32_t n = CALL_CHIME_SAMPLES; n < CAPTURE_FRAMES * UHURA_SAMPLES_PER_FRAME; ++n) {
        TEST_CHECK(g_out[n] == 0);
    }

    /* 5. Disabled chimes stay silent */
    DuplexGate_init(&gate, (DuplexGateConfigParams){
        .hangover_frames = { .count = 2U },
        .chime_mode      = CHIME_DISABLED
    });
    DuplexGate_trigger_incoming_chime(&gate);
    TEST_CHECK(!DuplexGate_is_chime_active(&gate));

    (void)printf("test_duplex_chime: all checks passed (peak %d)\n", (int)max_abs);
    return 0;
}
