#include "core/pcm_meter.h"

enum {
    DBFS_TABLE_SIZE = PCM_METER_FLOOR_DB + 1U,
    BAR_RANGE_DB    = 64U,
    BAR_DB_PER_CHAR = BAR_RANGE_DB / PCM_METER_BAR_CHARS
};

static_assert(BAR_DB_PER_CHAR * PCM_METER_BAR_CHARS == BAR_RANGE_DB,
              "Bar range must be a whole number of dB per character");

/* round(32767 * 10^(-k/20)) for k = 0..96, generated offline (no libm on target) */
static const uint16_t DBFS_AMPLITUDE[DBFS_TABLE_SIZE] = {
    32767, 29204, 26028, 23197, 20675, 18426, 16422, 14636, 13045, 11626,
    10362,  9235,  8231,  7336,  6538,  5827,  5193,  4628,  4125,  3677,
     3277,  2920,  2603,  2320,  2067,  1843,  1642,  1464,  1304,  1163,
     1036,   923,   823,   734,   654,   583,   519,   463,   413,   368,
      328,   292,   260,   232,   207,   184,   164,   146,   130,   116,
      104,    92,    82,    73,    65,    58,    52,    46,    41,    37,
       33,    29,    26,    23,    21,    18,    16,    15,    13,    12,
       10,     9,     8,     7,     7,     6,     5,     5,     4,     4,
        3,     3,     3,     2,     2,     2,     2,     1,     1,     1,
        1,     1,     1,     1,     1,     1,     1,
};

/* Smallest k (0..96) with value >= threshold(k); squared compares RMS without sqrt */
NODISCARD static DbfsLevel level_from_magnitude(uint64_t value, bool squared) {
    if (value == 0U) {
        return (DbfsLevel){ .db = -(int16_t)PCM_METER_FLOOR_DB };
    }
    for (uint32_t k = 0U; k < DBFS_TABLE_SIZE; ++k) {
        const uint64_t a = DBFS_AMPLITUDE[k];
        const uint64_t threshold = squared ? (a * a) : a;
        if (value >= threshold) {
            return (DbfsLevel){ .db = -(int16_t)k };
        }
    }
    return (DbfsLevel){ .db = -(int16_t)PCM_METER_FLOOR_DB };
}

NODISCARD PcmLevels PcmMeter_measure(PcmMonoSlice_Loaned pcm) {
    assert(pcm.samples != NULL);
    assert(pcm.frames.count > 0U);

    uint32_t peak  = 0U;
    uint64_t sumsq = 0U;
    for (size_t i = 0U; i < (size_t)pcm.frames.count; ++i) {
        const int32_t s   = pcm.samples[i];
        const uint32_t ab = (uint32_t)((s < 0) ? -s : s); /* -32768 -> 32768: still fits */
        if (ab > peak) {
            peak = ab;
        }
        sumsq += (uint64_t)ab * (uint64_t)ab;
    }
    const uint64_t mean_sq = sumsq / (uint64_t)pcm.frames.count;
    return (PcmLevels){
        .peak = level_from_magnitude(peak, false),
        .rms  = level_from_magnitude(mean_sq, true)
    };
}

NODISCARD VuBar_Owned PcmMeter_format_bar(DbfsLevel level) {
    VuBar_Owned bar = {0};
    int32_t db = level.db;
    if (db > 0) {
        db = 0;
    }
    /* Characters lit = (64 + db) / 2, clamped to 0..32 */
    int32_t lit = ((int32_t)BAR_RANGE_DB + db) / (int32_t)BAR_DB_PER_CHAR;
    if (lit < 0) {
        lit = 0;
    }
    if (lit > (int32_t)PCM_METER_BAR_CHARS) {
        lit = (int32_t)PCM_METER_BAR_CHARS;
    }
    for (int32_t i = 0; i < (int32_t)PCM_METER_BAR_CHARS; ++i) {
        bar.text[i] = (i < lit) ? '#' : '.';
    }
    bar.text[PCM_METER_BAR_CHARS] = '\0';
    return bar;
}
