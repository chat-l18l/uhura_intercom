#ifndef UHURA_CORE_TONE_SYNTH_H
#define UHURA_CORE_TONE_SYNTH_H

#include "core/types.h"

/* =========================================================================
 * Pop-Free Integer Sine Tone Synthesizer (AGENTS.md Rule 1, 3, 4, 5 & 6)
 *
 * Deterministic phase-accumulator sine (256-entry Q15 LUT, zero floating
 * point, zero libm) with a linear fade-in AND fade-out envelope, so a tone
 * never starts or stops with a step (= audible click). Phase continues across
 * 20 ms frames; after the tone ends the synth writes exact digital silence.
 *
 * Used by ESP32 bring-up (440 Hz test tone, Step B2b) and the UHURA chime
 * (Step B2c). 100% platform-free, unit-tested on the Linux host.
 * ========================================================================= */

enum {
    TONE_SYNTH_MIN_FREQ_HZ  = 20U,
    TONE_SYNTH_MAX_FREQ_HZ  = UHURA_SAMPLE_RATE_HZ / 4U, /* 12 kHz: >= 4 samples per period */
    TONE_SYNTH_MAX_DURATION_MS = 10000U,                 /* Bounded: never "endless" */
    TONE_SYNTH_MAX_FADE_MS  = 500U
};

typedef struct { uint16_t hz;  } ToneFreqHz;
typedef struct { uint16_t q15; } ToneLevelQ15; /* Peak amplitude 0..32767 (32767 = 0 dBFS) */

typedef enum {
    TONE_SYNTH_OK = 0,
    TONE_SYNTH_ERR_FREQ,
    TONE_SYNTH_ERR_DURATION,
    TONE_SYNTH_ERR_FADE,
    TONE_SYNTH_ERR_LEVEL
} ToneSynthError;

typedef struct {
    ToneFreqHz   freq;
    DurationMs   duration; /* Total length including both fades */
    DurationMs   fade;     /* Length of the fade-in and of the fade-out (each) */
    ToneLevelQ15 peak;
} ToneParams;

typedef struct {
    uint32_t phase_q32;
    uint32_t step_q32;
    uint32_t total_samples;
    uint32_t done_samples;
    uint32_t fade_samples;
    uint16_t peak_q15;
    bool     is_active;
    bool     is_initialized;
} ToneSynth_Owned;

void ToneSynth_init(ToneSynth_Owned *ctx);

/* Starts (or restarts, phase reset to 0) a tone. On error the synth is silent. */
NODISCARD ToneSynthError ToneSynth_start(ToneSynth_Owned *ctx, ToneParams params);

/* Overwrites every sample of `out` with the next tone samples (silence after
 * the end). Returns true while the tone still has samples left afterwards. */
NODISCARD bool ToneSynth_render(ToneSynth_Owned *ctx, PcmMonoSliceMut_Loaned out);

NODISCARD bool ToneSynth_is_active(const ToneSynth_Owned *ctx);

#endif /* UHURA_CORE_TONE_SYNTH_H */
