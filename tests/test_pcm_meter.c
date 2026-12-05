#include "core/pcm_meter.h"

#include <string.h>
#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static int16_t g_buf[UHURA_SAMPLES_PER_FRAME];

static PcmLevels measure(void) {
    return PcmMeter_measure((PcmMonoSlice_Loaned){
        .samples = g_buf, .frames = { .count = (uint16_t)UHURA_SAMPLES_PER_FRAME } });
}

int main(void) {
    /* 1. Digital silence -> floor */
    memset(g_buf, 0, sizeof(g_buf));
    PcmLevels lv = measure();
    TEST_CHECK(lv.peak.db == -96 && lv.rms.db == -96);

    /* 2. Full-scale square wave -> 0 dBFS peak and RMS */
    for (size_t i = 0U; i < UHURA_SAMPLES_PER_FRAME; ++i) {
        g_buf[i] = (i % 2U == 0U) ? INT16_MAX : (int16_t)-INT16_MAX;
    }
    lv = measure();
    TEST_CHECK(lv.peak.db == 0 && lv.rms.db == 0);

    /* 3. INT16_MIN does not overflow the magnitude */
    g_buf[0] = INT16_MIN;
    TEST_CHECK(measure().peak.db == 0);

    /* 4. Half scale (16384) -> -6 dBFS (20*log10(0.5) = -6.02) */
    for (size_t i = 0U; i < UHURA_SAMPLES_PER_FRAME; ++i) {
        g_buf[i] = (i % 2U == 0U) ? 16384 : -16384;
    }
    lv = measure();
    TEST_CHECK(lv.peak.db == -7 || lv.peak.db == -6);
    TEST_CHECK(lv.rms.db == lv.peak.db); /* Square wave: RMS == peak */

    /* 5. Square wave at amplitude 33 (~ -60 dBFS) */
    for (size_t i = 0U; i < UHURA_SAMPLES_PER_FRAME; ++i) {
        g_buf[i] = (i % 2U == 0U) ? 33 : -33;
    }
    lv = measure();
    TEST_CHECK(lv.peak.db <= -59 && lv.peak.db >= -61);

    /* 6. Bar: -64 dBFS and below empty, 0 dBFS full, -32 dBFS half */
    VuBar_Owned bar = PcmMeter_format_bar((DbfsLevel){ .db = -96 });
    TEST_CHECK(strlen(bar.text) == PCM_METER_BAR_CHARS);
    TEST_CHECK(strchr(bar.text, '#') == NULL);
    bar = PcmMeter_format_bar((DbfsLevel){ .db = 0 });
    TEST_CHECK(strchr(bar.text, '.') == NULL);
    bar = PcmMeter_format_bar((DbfsLevel){ .db = -32 });
    TEST_CHECK(bar.text[15] == '#' && bar.text[16] == '.');

    (void)printf("test_pcm_meter: all checks passed\n");
    return 0;
}
