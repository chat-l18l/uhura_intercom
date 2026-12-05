#include "platform/esp32/i2s_pcm_convert.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static int16_t conv(int32_t raw, uint8_t db) {
    return I2sPcm_slot_to_pcm16((I2sSlotSample){ .raw = raw }, (MicPreGainDb){ .db = db });
}

int main(void) {
    /* 1. Gain validation: only 0/6/12/18/24 dB */
    TEST_CHECK(MicPreGain_is_valid((MicPreGainDb){ .db = 0U }));
    TEST_CHECK(MicPreGain_is_valid((MicPreGainDb){ .db = 24U }));
    TEST_CHECK(!MicPreGain_is_valid((MicPreGainDb){ .db = 7U }));
    TEST_CHECK(!MicPreGain_is_valid((MicPreGainDb){ .db = 30U }));

    /* 2. 0 dB = top 16 bits of the MSB-aligned 32-bit slot, sign preserved */
    TEST_CHECK(conv(0x12345600, 0U) == 0x1234);
    TEST_CHECK(conv(-0x12345600, 0U) == -0x1234);
    TEST_CHECK(conv(INT32_MAX, 0U) == INT16_MAX);
    TEST_CHECK(conv(INT32_MIN, 0U) == INT16_MIN);
    TEST_CHECK(conv(0, 24U) == 0);

    /* 3. Each +6 dB step doubles the value */
    TEST_CHECK(conv(0x00100000, 0U) == 0x0010);
    TEST_CHECK(conv(0x00100000, 6U) == 0x0020);
    TEST_CHECK(conv(0x00100000, 24U) == 0x0100);
    TEST_CHECK(conv(-0x00100000, 24U) == -0x0100);

    /* 4. Saturation instead of wrap-around at high gain */
    TEST_CHECK(conv(0x10000000, 24U) == INT16_MAX);  /* 0x1000 * 16 = 0x10000 -> clip */
    TEST_CHECK(conv(-0x10000000, 24U) == INT16_MIN);
    TEST_CHECK(conv(INT32_MIN, 24U) == INT16_MIN);

    /* 5. Slot extraction + activity: left = mic, right = absent (pull-down zeros) */
    int32_t words[8] = { 0x01000000, 0, -0x02000000, 0, 0x00000100, 0, 0, 0 };
    const I2sStereoWords_Loaned src = { .words = words, .frames = 4U };
    int16_t mono[4] = { 7, 7, 7, 7 };
    I2sPcm_extract_mono(src, MIC_SLOT_LEFT, (MicPreGainDb){ .db = 0U },
                        (PcmMonoSliceMut_Loaned){ .samples = mono, .frames = { .count = 4U } });
    TEST_CHECK(mono[0] == 0x0100 && mono[1] == -0x0200 && mono[2] == 0 && mono[3] == 0);

    const I2sSlotActivity left  = I2sPcm_slot_activity(src, MIC_SLOT_LEFT);
    const I2sSlotActivity right = I2sPcm_slot_activity(src, MIC_SLOT_RIGHT);
    TEST_CHECK(left.nonzero_samples == 3U);
    TEST_CHECK(left.peak_abs24 == 0x020000U);
    TEST_CHECK(right.nonzero_samples == 0U);
    TEST_CHECK(right.peak_abs24 == 0U);

    (void)printf("test_i2s_pcm_convert: all checks passed\n");
    return 0;
}
