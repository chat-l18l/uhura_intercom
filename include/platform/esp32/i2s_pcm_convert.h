#ifndef UHURA_PLATFORM_ESP32_I2S_PCM_CONVERT_H
#define UHURA_PLATFORM_ESP32_I2S_PCM_CONVERT_H

#include "platform/esp32/board_profile.h"

/* =========================================================================
 * I2S MEMS Microphone Slot -> PCM16 Conversion (pure, host-tested)
 *
 * ICS-43434 / INMP441 send 24-bit two's complement, MSB-first, in a 32-bit
 * I2S slot (datasheet DS-000069 "I2S Data Interface"). The ESP32 stores it
 * MSB-aligned in each 32-bit RX word (ESP-IDF I2S docs). With 0 dB pre-gain
 * PCM16 = top 16 bits; each +6 dB step doubles the value with saturation,
 * so a loud sound clips instead of wrapping around (no "crack").
 * Header-only, no ESP-IDF headers: tests/test_i2s_pcm_convert.c.
 * ========================================================================= */

enum {
    MIC_PRE_GAIN_STEP_DB = 6U,
    MIC_PRE_GAIN_MAX_DB  = 24U
};

typedef enum {
    MIC_SLOT_LEFT  = 0, /* WS low:  mic with LR = GND (U7) */
    MIC_SLOT_RIGHT = 1  /* WS high: mic with LR = 3V3 (U8) */
} MicSlot;

typedef struct { int32_t raw; } I2sSlotSample;

/* Interleaved stereo RX words [L0, R0, L1, R1, ...] */
typedef struct {
    const int32_t *words;
    size_t         frames; /* Stereo frames (word count / 2) */
} I2sStereoWords_Loaned;

/* Per-slot activity of one block: an absent mic + pull-down reads exact zeros */
typedef struct {
    uint32_t nonzero_samples;
    uint32_t peak_abs24;      /* Peak magnitude in 24-bit units */
} I2sSlotActivity;

NODISCARD static inline bool MicPreGain_is_valid(MicPreGainDb gain) {
    return (gain.db % MIC_PRE_GAIN_STEP_DB == 0U) && (gain.db <= MIC_PRE_GAIN_MAX_DB);
}

NODISCARD static inline int16_t I2sPcm_slot_to_pcm16(I2sSlotSample s, MicPreGainDb gain) {
    assert(MicPreGain_is_valid(gain));
    const uint32_t shift = (uint32_t)(gain.db / MIC_PRE_GAIN_STEP_DB);
    /* Multiply/divide instead of shifting a negative number (UB-free) */
    const int64_t v = ((int64_t)s.raw * ((int64_t)1 << shift)) / 65536;
    if (v > INT16_MAX) {
        return INT16_MAX;
    }
    if (v < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)v;
}

/* Extracts one slot as mono PCM16 into `out` (frames must match) */
static inline void I2sPcm_extract_mono(
    I2sStereoWords_Loaned  src,
    MicSlot                slot,
    MicPreGainDb           gain,
    PcmMonoSliceMut_Loaned out
) {
    assert(src.words != NULL);
    assert(out.samples != NULL);
    assert(src.frames == (size_t)out.frames.count);
    const size_t offset = (slot == MIC_SLOT_RIGHT) ? 1U : 0U;
    for (size_t i = 0U; i < src.frames; ++i) {
        out.samples[i] = I2sPcm_slot_to_pcm16(
            (I2sSlotSample){ .raw = src.words[(i * 2U) + offset] }, gain);
    }
}

NODISCARD static inline I2sSlotActivity I2sPcm_slot_activity(I2sStereoWords_Loaned src, MicSlot slot) {
    assert(src.words != NULL);
    const size_t offset = (slot == MIC_SLOT_RIGHT) ? 1U : 0U;
    I2sSlotActivity act = {0};
    for (size_t i = 0U; i < src.frames; ++i) {
        const int32_t s24 = src.words[(i * 2U) + offset] / 256; /* 24-bit value */
        const uint32_t ab = (uint32_t)((s24 < 0) ? -s24 : s24);
        if (s24 != 0) {
            ++act.nonzero_samples;
        }
        if (ab > act.peak_abs24) {
            act.peak_abs24 = ab;
        }
    }
    return act;
}

#endif /* UHURA_PLATFORM_ESP32_I2S_PCM_CONVERT_H */
