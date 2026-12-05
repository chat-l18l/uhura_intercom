#include "core/tone_synth.h"

enum {
    SINE_LUT_SIZE  = 256U,
    SINE_LUT_SHIFT = 24U, /* phase_q32 >> 24 -> 0..255 */
    Q15_ONE        = 32768
};

static_assert((1UL << (32U - SINE_LUT_SHIFT)) == SINE_LUT_SIZE,
              "LUT index must use the top 8 phase bits");
static_assert(TONE_SYNTH_MAX_FADE_MS * 2U <= TONE_SYNTH_MAX_DURATION_MS,
              "Max fade-in + fade-out must fit in max duration");
/* Worst-case intermediate: 32767 * 32767 * max fade samples must fit int64 */
static_assert((int64_t)32767 * 32767 * (int64_t)(TONE_SYNTH_MAX_FADE_MS * 48U) < INT64_MAX,
              "Envelope product must not overflow int64");

/* sin(2*pi*i/256) * 32767, generated offline (no libm on target) */
static const int16_t SINE_Q15_256[SINE_LUT_SIZE] = {
         0,    804,   1608,   2410,   3212,   4011,   4808,   5602,
      6393,   7179,   7962,   8739,   9512,  10278,  11039,  11793,
     12539,  13279,  14010,  14732,  15446,  16151,  16846,  17530,
     18204,  18868,  19519,  20159,  20787,  21403,  22005,  22594,
     23170,  23731,  24279,  24811,  25329,  25832,  26319,  26790,
     27245,  27683,  28105,  28510,  28898,  29268,  29621,  29956,
     30273,  30571,  30852,  31113,  31356,  31580,  31785,  31971,
     32137,  32285,  32412,  32521,  32609,  32678,  32728,  32757,
     32767,  32757,  32728,  32678,  32609,  32521,  32412,  32285,
     32137,  31971,  31785,  31580,  31356,  31113,  30852,  30571,
     30273,  29956,  29621,  29268,  28898,  28510,  28105,  27683,
     27245,  26790,  26319,  25832,  25329,  24811,  24279,  23731,
     23170,  22594,  22005,  21403,  20787,  20159,  19519,  18868,
     18204,  17530,  16846,  16151,  15446,  14732,  14010,  13279,
     12539,  11793,  11039,  10278,   9512,   8739,   7962,   7179,
      6393,   5602,   4808,   4011,   3212,   2410,   1608,    804,
         0,   -804,  -1608,  -2410,  -3212,  -4011,  -4808,  -5602,
     -6393,  -7179,  -7962,  -8739,  -9512, -10278, -11039, -11793,
    -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530,
    -18204, -18868, -19519, -20159, -20787, -21403, -22005, -22594,
    -23170, -23731, -24279, -24811, -25329, -25832, -26319, -26790,
    -27245, -27683, -28105, -28510, -28898, -29268, -29621, -29956,
    -30273, -30571, -30852, -31113, -31356, -31580, -31785, -31971,
    -32137, -32285, -32412, -32521, -32609, -32678, -32728, -32757,
    -32767, -32757, -32728, -32678, -32609, -32521, -32412, -32285,
    -32137, -31971, -31785, -31580, -31356, -31113, -30852, -30571,
    -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
    -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731,
    -23170, -22594, -22005, -21403, -20787, -20159, -19519, -18868,
    -18204, -17530, -16846, -16151, -15446, -14732, -14010, -13279,
    -12539, -11793, -11039, -10278,  -9512,  -8739,  -7962,  -7179,
     -6393,  -5602,  -4808,  -4011,  -3212,  -2410,  -1608,   -804,
};

NODISCARD static uint32_t ms_to_samples(DurationMs d) {
    return d.ms * (UHURA_SAMPLE_RATE_HZ / 1000U);
}

void ToneSynth_init(ToneSynth_Owned *ctx) {
    assert(ctx != NULL);
    *ctx = (ToneSynth_Owned){0};
    ctx->is_initialized = true;
}

NODISCARD ToneSynthError ToneSynth_start(ToneSynth_Owned *ctx, ToneParams params) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    ctx->is_active = false;

    if (params.freq.hz < TONE_SYNTH_MIN_FREQ_HZ || params.freq.hz > TONE_SYNTH_MAX_FREQ_HZ) {
        return TONE_SYNTH_ERR_FREQ;
    }
    if (params.duration.ms == 0U || params.duration.ms > TONE_SYNTH_MAX_DURATION_MS) {
        return TONE_SYNTH_ERR_DURATION;
    }
    if (params.fade.ms > TONE_SYNTH_MAX_FADE_MS || (params.fade.ms * 2U) > params.duration.ms) {
        return TONE_SYNTH_ERR_FADE;
    }
    if (params.peak.q15 > (uint16_t)INT16_MAX) {
        return TONE_SYNTH_ERR_LEVEL;
    }

    ctx->phase_q32     = 0U; /* Starts at a zero crossing */
    ctx->step_q32      = (uint32_t)(((uint64_t)params.freq.hz << 32U) / UHURA_SAMPLE_RATE_HZ);
    ctx->total_samples = ms_to_samples(params.duration);
    ctx->fade_samples  = ms_to_samples(params.fade);
    ctx->done_samples  = 0U;
    ctx->peak_q15      = params.peak.q15;
    ctx->is_active     = true;

    assert(ctx->step_q32 > 0U);
    assert(ctx->fade_samples * 2U <= ctx->total_samples);
    return TONE_SYNTH_OK;
}

/* Linear envelope weight in [0, fade]: ramps up from n = 0, down to the last sample */
NODISCARD static uint32_t envelope_weight(const ToneSynth_Owned *ctx, uint32_t n) {
    const uint32_t from_end = ctx->total_samples - n; /* >= 1 for n < total */
    uint32_t w = (n < from_end) ? n : from_end;
    if (w > ctx->fade_samples) {
        w = ctx->fade_samples;
    }
    return w;
}

NODISCARD static int16_t next_sample(ToneSynth_Owned *ctx) {
    const uint32_t n   = ctx->done_samples;
    const size_t   idx = (size_t)(ctx->phase_q32 >> SINE_LUT_SHIFT);
    int64_t v = ((int64_t)SINE_Q15_256[idx] * (int64_t)ctx->peak_q15) / Q15_ONE;

    if (ctx->fade_samples > 0U) {
        v = (v * (int64_t)envelope_weight(ctx, n)) / (int64_t)ctx->fade_samples;
    }

    ctx->phase_q32 += ctx->step_q32; /* Wraps modulo 2^32 by design */
    ctx->done_samples = n + 1U;
    if (ctx->done_samples >= ctx->total_samples) {
        ctx->is_active = false;
    }

    assert(v <= INT16_MAX && v >= -INT16_MAX);
    return (int16_t)v;
}

NODISCARD bool ToneSynth_render(ToneSynth_Owned *ctx, PcmMonoSliceMut_Loaned out) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(out.samples != NULL);

    for (size_t i = 0U; i < (size_t)out.frames.count; ++i) {
        out.samples[i] = ctx->is_active ? next_sample(ctx) : 0;
    }
    return ctx->is_active;
}

NODISCARD bool ToneSynth_is_active(const ToneSynth_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->is_active;
}
