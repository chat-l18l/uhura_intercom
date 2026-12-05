#include "platform/esp32/bringup_esp32.h"

#include "core/pcm_meter.h"
#include "esp_timer.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* =========================================================================
 * Step B3 — Audio Capture: Mic Detection, VU Meter & Record/Play Back
 *
 *   Init:  Opus encoder/decoder (MCU speech profile, PSRAM), recorder (PSRAM),
 *          AudioDsp (HPF + AGC). Mic self-test (A3.0): 500 ms per-slot activity
 *          (absent mic + GPIO13 pull-down = exact zeros), auto-select the source,
 *          then a 2 s capture health run (0 overruns, TX == RX).
 *   SW4:   hold = record (max 2.0 s, stops on release), then play back.
 *   [l]    record 2.0 s, play back (after DSP)
 *   [o]    record 2.0 s, transcode every frame through Opus 36 kbps + FEC
 *          (exact B4 profile), print encode/decode us + bytes, play back
 *   [s]    cycle source: synthetic 440 Hz -> U7 (left) -> U8 (right)
 *   [v]    5 s VU meter only (no playback: speaker + mic on one board would howl)
 *
 * Recording and playback never overlap, so there is no acoustic feedback.
 * ========================================================================= */

enum {
    B3_DETECT_MS             = 500U,
    B3_DETECT_MIN_ACTIVE_PCT = 80U,   /* >= 80 % of blocks non-zero = mic present */
    B3_HEALTH_FRAMES         = 100U,  /* 2.0 s capture health run at boot */
    B3_VU_FRAMES             = 250U,  /* 5.0 s [v] meter */
    B3_VU_PRINT_EVERY        = 5U,    /* 100 ms per VU line */
    B3_CAPTURE_POLL_MS       = 5U,
    B3_CAPTURE_MAX_POLLS     = 20U,   /* 100 ms without a block = capture stalled */
    B3_RING_TARGET_FILL      = 4U,
    B3_PRODUCER_PERIOD_MS    = 5U,
    B3_PRODUCER_MAX_ITER     = 2000U,
    B3_DRAIN_MS              = 60U,
    B3_OPUS_SESSION_ID       = 0xB3U
};

static_assert((uint32_t)B3_RING_TARGET_FILL < (uint32_t)UHURA_SPSC_RING_CAPACITY,
              "Playback fill target must fit the ring");

typedef enum {
    RECORD_HOLD_SW4 = 0, /* Stops when SW4 is released (or at 2.0 s) */
    RECORD_FIXED_2S = 1
} RecordTriggerMode;

typedef enum {
    PLAYBACK_DIRECT = 0,
    PLAYBACK_VIA_OPUS = 1
} PlaybackPath;

NODISCARD static const char *source_name(MicSourceMode s) {
    switch (s) {
        case MIC_SOURCE_I2S_LEFT:  return "U7 links (LR=GND)";
        case MIC_SOURCE_I2S_RIGHT: return "U8 rechts (LR=3V3)";
        case MIC_SOURCE_SYNTH_TONE:
        default:                   return "synthetisch 440 Hz (-20 dBFS)";
    }
}

/* Peak of a 24-bit magnitude, expressed in dBFS of the 16-bit (0 dB gain) scale */
NODISCARD static DbfsLevel peak24_to_dbfs(uint32_t peak24) {
    const uint32_t p16 = peak24 / 256U;
    const int16_t one = (int16_t)((p16 > (uint32_t)INT16_MAX) ? (uint32_t)INT16_MAX : p16);
    return PcmMeter_measure((PcmMonoSlice_Loaned){
        .samples = &one, .frames = { .count = 1U } }).peak;
}

static void drain_capture_ring(BringupTaskContext_Owned *ctx) {
    PcmFrame_Owned junk = {0};
    for (uint32_t i = 0U; i < (uint32_t)UHURA_SPSC_RING_CAPACITY + 2U; ++i) {
        if (SpscPcmRing_pop_move(&ctx->sram_audio->capture_ring, &junk) != RING_OK) {
            break;
        }
    }
}

/* Waits (bounded) for the next captured block from the audio task */
NODISCARD static bool capture_next(BringupTaskContext_Owned *ctx, PcmFrame_Owned *out) {
    for (uint32_t poll = 0U; poll < B3_CAPTURE_MAX_POLLS; ++poll) {
        if (SpscPcmRing_pop_move(&ctx->sram_audio->capture_ring, out) == RING_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(B3_CAPTURE_POLL_MS));
    }
    return false;
}

static void open_capture(BringupTaskContext_Owned *ctx) {
    drain_capture_ring(ctx);
    AudioI2s_set_capture(&ctx->rt->audio_i2s, CAPTURE_GATE_ON);
}

static void close_capture(BringupTaskContext_Owned *ctx) {
    AudioI2s_set_capture(&ctx->rt->audio_i2s, CAPTURE_GATE_OFF);
    vTaskDelay(pdMS_TO_TICKS(UHURA_FRAME_DURATION_MS + 5U)); /* Let an in-flight block land */
    drain_capture_ring(ctx);
}

static void print_vu(uint32_t frame_no, PcmLevels lv) {
    const VuBar_Owned bar = PcmMeter_format_bar(lv.peak);
    printf("  [VU %4" PRIu32 " ms] |%s| piek %4d dBFS  rms %4d dBFS\n",
           frame_no * (uint32_t)UHURA_FRAME_DURATION_MS, bar.text, (int)lv.peak.db, (int)lv.rms.db);
}

/* ---- A3.0 mic detection ------------------------------------------------- */

typedef struct {
    bool     present;
    uint32_t active_blocks;
    uint32_t total_blocks;
    uint32_t peak24;
} SlotDetection;

static void detect_mics(BringupTaskContext_Owned *ctx, SlotDetection out[2]) {
    const AudioI2sStats     s0 = AudioI2s_stats(&ctx->rt->audio_i2s);
    const AudioI2sSlotStats a0 = AudioI2s_slot_stats(&ctx->rt->audio_i2s);
    vTaskDelay(pdMS_TO_TICKS(B3_DETECT_MS));
    const AudioI2sStats     s1 = AudioI2s_stats(&ctx->rt->audio_i2s);
    const AudioI2sSlotStats a1 = AudioI2s_slot_stats(&ctx->rt->audio_i2s);

    const uint32_t blocks = s1.rx_blocks - s0.rx_blocks;
    for (uint32_t slot = 0U; slot < 2U; ++slot) {
        const uint32_t active = a1.nonzero_blocks[slot] - a0.nonzero_blocks[slot];
        out[slot] = (SlotDetection){
            .present       = (blocks > 0U) && (active * 100U >= blocks * B3_DETECT_MIN_ACTIVE_PCT),
            .active_blocks = active,
            .total_blocks  = blocks,
            .peak24        = a1.last_peak24[slot]
        };
    }
}

/* ---- playback (producer side of the playback ring) ---------------------- */

typedef struct {
    uint32_t pushed;
    uint32_t audio_blocks;
    uint32_t audio_to_silence;
    uint32_t io_errors;
} B3PlaybackReport;

NODISCARD static B3PlaybackReport play_recording(BringupTaskContext_Owned *ctx) {
    LoopbackRecorder_Owned *rec  = &ctx->psram_capture->recorder;
    SpscPcmRing_Owned      *ring = &ctx->sram_audio->playback_ring;
    const AudioI2sStats before = AudioI2s_stats(&ctx->rt->audio_i2s);
    B3PlaybackReport rep = {0};

    for (uint32_t it = 0U; it < B3_PRODUCER_MAX_ITER; ++it) {
        while (LoopbackRecorder_state(rec) == RECORDER_PLAYING &&
               SpscPcmRing_available_slots(ring).count < B3_RING_TARGET_FILL) {
            PcmFrame_Owned frame = {0};
            if (!LoopbackRecorder_pop_playback(rec, &frame)) {
                break;
            }
            const RingStatus rs = SpscPcmRing_push_move(ring, &frame);
            assert(rs == RING_OK);
            (void)rs;
            ++rep.pushed;
        }
        if (LoopbackRecorder_state(rec) != RECORDER_PLAYING &&
            SpscPcmRing_available_slots(ring).count == 0U) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(B3_PRODUCER_PERIOD_MS));
    }
    vTaskDelay(pdMS_TO_TICKS(B3_DRAIN_MS));

    const AudioI2sStats after = AudioI2s_stats(&ctx->rt->audio_i2s);
    rep.audio_blocks     = after.tx_audio_blocks - before.tx_audio_blocks;
    rep.audio_to_silence = after.audio_to_silence - before.audio_to_silence;
    rep.io_errors        = after.io_errors - before.io_errors;
    return rep;
}

/* ---- Opus loopback: transcode the recording in place -------------------- */

typedef struct {
    uint32_t frames;
    uint64_t enc_sum_us;
    uint64_t enc_max_us;
    uint64_t dec_sum_us;
    uint64_t dec_max_us;
    uint32_t bytes_sum;
    uint32_t bytes_max;
    uint32_t errors;
} OpusLoopReport;

NODISCARD static OpusLoopReport transcode_via_opus(BringupTaskContext_Owned *ctx) {
    EspPsramCaptureArena_Owned *pa = ctx->psram_capture;
    const FrameCount n = LoopbackRecorder_recorded(&pa->recorder);
    OpusLoopReport rep = {0};

    OpusDecoder_reset(&pa->decoder);
    for (uint16_t i = 0U; i < n.count; ++i) {
        const PcmMonoSliceMut_Loaned m =
            LoopbackRecorder_loan_frame_mut(&pa->recorder, (RecorderFrameIndex){ .index = i });

        const int64_t t0 = esp_timer_get_time();
        const CodecError eerr = OpusEncoder_encode_frame(&pa->encoder, (OpusEncodeParams){
            .pcm_in  = { .samples = m.samples, .frames = m.frames },
            .session = { .id = B3_OPUS_SESSION_ID },
            .seq     = { .num = i }
        }, &pa->packet);
        const int64_t t1 = esp_timer_get_time();
        CodecError derr = CODEC_ERR_DECODE_FAILED;
        if (eerr == CODEC_OK) {
            derr = OpusDecoder_decode_packet(&pa->decoder, EncodedFrame_loan(&pa->packet), &pa->decoded);
        }
        const int64_t t2 = esp_timer_get_time();

        if (eerr != CODEC_OK || derr != CODEC_OK) {
            ++rep.errors;
            memset(m.samples, 0, (size_t)m.frames.count * sizeof(int16_t)); /* Never play garbage */
            continue;
        }
        memcpy(m.samples, pa->decoded.samples, (size_t)m.frames.count * sizeof(int16_t));

        const uint64_t enc_us = (uint64_t)(t1 - t0);
        const uint64_t dec_us = (uint64_t)(t2 - t1);
        rep.enc_sum_us += enc_us;
        rep.dec_sum_us += dec_us;
        rep.enc_max_us  = (enc_us > rep.enc_max_us) ? enc_us : rep.enc_max_us;
        rep.dec_max_us  = (dec_us > rep.dec_max_us) ? dec_us : rep.dec_max_us;
        const uint32_t bytes = (uint32_t)pa->packet.len;
        rep.bytes_sum  += bytes;
        rep.bytes_max   = (bytes > rep.bytes_max) ? bytes : rep.bytes_max;
        ++rep.frames;
    }
    return rep;
}

static void print_opus_report(OpusLoopReport r) {
    if (r.frames == 0U) {
        printf("  ! Opus: geen enkel frame gelukt (%" PRIu32 " fouten)\n", r.errors);
        return;
    }
    printf("  - Opus 36 kbps + FEC (MCU speech): %" PRIu32 " frames, %" PRIu32 " fouten\n",
           r.frames, r.errors);
    printf("  - Encode         : gem. %" PRIu64 " us | piek %" PRIu64 " us (budget 20000 us)\n",
           r.enc_sum_us / r.frames, r.enc_max_us);
    printf("  - Decode         : gem. %" PRIu64 " us | piek %" PRIu64 " us\n",
           r.dec_sum_us / r.frames, r.dec_max_us);
    printf("  - Pakketgrootte  : gem. %" PRIu32 " B | max %" PRIu32 " B (Opus payload)\n",
           r.bytes_sum / r.frames, r.bytes_max);
}

/* ---- record ------------------------------------------------------------- */

typedef struct {
    RecorderEvent event;
    uint32_t      frames;
    DbfsLevel     max_peak;
    uint32_t      overruns;
    bool          stalled;
} RecordReport;

NODISCARD static RecordReport record(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3,
                                     RecordTriggerMode mode) {
    LoopbackRecorder_Owned *rec = &ctx->psram_capture->recorder;
    RecordReport rep = { .event = RECORDER_EVENT_NONE, .max_peak = { .db = -96 } };
    const AudioI2sStats s0 = AudioI2s_stats(&ctx->rt->audio_i2s);

    const bool started = LoopbackRecorder_start(rec);
    assert(started);
    (void)started;
    open_capture(ctx);

    /* Bounded: the recorder stops by itself at UHURA_LOOPBACK_MAX_FRAMES */
    for (uint32_t i = 0U; i < (uint32_t)UHURA_LOOPBACK_MAX_FRAMES + 2U; ++i) {
        PcmFrame_Owned frame = {0};
        if (!capture_next(ctx, &frame)) {
            rep.stalled = true;
            break;
        }
        AudioDsp_process_capture(&b3->dsp, PcmFrame_loan_mut(&frame));
        const PcmLevels lv = PcmMeter_measure(PcmFrame_loan(&frame));
        if (lv.peak.db > rep.max_peak.db) {
            rep.max_peak = lv.peak;
        }
        if ((i % B3_VU_PRINT_EVERY) == 0U) {
            print_vu(i, lv);
        }
        const PttButtonState trigger = (mode == RECORD_HOLD_SW4)
            ? BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board)
            : PTT_PRESSED;
        rep.event = LoopbackRecorder_push_capture(rec, &frame, trigger);
        if (rep.event != RECORDER_EVENT_NONE) {
            break;
        }
    }
    close_capture(ctx); /* Mic path closed immediately after the stop decision */

    if (LoopbackRecorder_state(rec) == RECORDER_RECORDING) {
        /* Stalled capture: abandon the take safely (pushing RELEASED ends recording) */
        PcmFrame_Owned none = {0};
        rep.event = LoopbackRecorder_push_capture(rec, &none, PTT_RELEASED);
    }
    rep.frames   = LoopbackRecorder_recorded(rec).count;
    rep.overruns = AudioI2s_stats(&ctx->rt->audio_i2s).cap_overruns - s0.cap_overruns;
    return rep;
}

NODISCARD static const char *event_name(RecorderEvent ev) {
    switch (ev) {
        case RECORDER_EVENT_STOPPED_RELEASE: return "knop losgelaten";
        case RECORDER_EVENT_STOPPED_FULL:    return "2,0 s plafond bereikt";
        case RECORDER_EVENT_EMPTY:           return "leeg (te kort ingedrukt)";
        case RECORDER_EVENT_IGNORED:         return "genegeerd";
        case RECORDER_EVENT_NONE:
        default:                             return "afgebroken";
    }
}

static void record_and_play(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3,
                            RecordTriggerMode mode, PlaybackPath path) {
    if (!ctx->rt->amp.is_playing) {
        printf("  Versterker staat uit: eerst [r].\n");
        return;
    }
    if (path == PLAYBACK_VIA_OPUS && !b3->codec_ready) {
        printf("  Opus niet beschikbaar (init faalde).\n");
        return;
    }
    printf("\n  OPNAME (%s) bron: %s%s\n",
           (mode == RECORD_HOLD_SW4) ? "zolang SW4 ingedrukt, max 2,0 s" : "2,0 s",
           source_name(b3->source),
           (path == PLAYBACK_VIA_OPUS) ? " -> via Opus" : "");

    const RecordReport rr = record(ctx, b3, mode);
    printf("  - Gestopt        : %s na %" PRIu32 " frames (%" PRIu32 ".%02" PRIu32 " s)\n",
           event_name(rr.event), rr.frames,
           (rr.frames * 20U) / 1000U, ((rr.frames * 20U) % 1000U) / 10U);
    printf("  - Max niveau     : %d dBFS | capture-overruns %" PRIu32 "%s\n",
           (int)rr.max_peak.db, rr.overruns, rr.stalled ? " | ! CAPTURE STOND STIL" : "");
    if (LoopbackRecorder_state(&ctx->psram_capture->recorder) != RECORDER_PLAYING) {
        return;
    }

    if (path == PLAYBACK_VIA_OPUS) {
        print_opus_report(transcode_via_opus(ctx));
    }
    const uint32_t expected = rr.frames;
    const B3PlaybackReport pr = play_recording(ctx);
    const bool ok = (pr.pushed == expected) && (pr.audio_blocks == expected) &&
                    (pr.audio_to_silence == 1U) && (pr.io_errors == 0U);
    printf("  - Afspelen       : %" PRIu32 "/%" PRIu32 " frames, %" PRIu32
           " audioblokken, audio->stilte %" PRIu32 ", I/O-fouten %" PRIu32 " -> %s\n",
           pr.pushed, expected, pr.audio_blocks, pr.audio_to_silence, pr.io_errors,
           ok ? "PASS" : "FAIL");
}

/* ---- [v] VU meter only ---------------------------------------------------- */

static void vu_meter(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3, uint32_t frames,
                     uint32_t print_every) {
    const AudioI2sStats s0 = AudioI2s_stats(&ctx->rt->audio_i2s);
    DbfsLevel min_rms = { .db = 0 };
    DbfsLevel max_peak = { .db = -96 };
    uint32_t got = 0U;

    open_capture(ctx);
    for (uint32_t i = 0U; i < frames; ++i) {
        PcmFrame_Owned frame = {0};
        if (!capture_next(ctx, &frame)) {
            break;
        }
        AudioDsp_process_capture(&b3->dsp, PcmFrame_loan_mut(&frame));
        const PcmLevels lv = PcmMeter_measure(PcmFrame_loan(&frame));
        min_rms  = (lv.rms.db < min_rms.db) ? lv.rms : min_rms;
        max_peak = (lv.peak.db > max_peak.db) ? lv.peak : max_peak;
        if ((i % print_every) == 0U) {
            print_vu(i, lv);
        }
        ++got;
    }
    close_capture(ctx);

    const AudioI2sStats s1 = AudioI2s_stats(&ctx->rt->audio_i2s);
    printf("  - %" PRIu32 "/%" PRIu32 " blokken | overruns %" PRIu32 " | TX %" PRIu32 " RX %" PRIu32
           " | I/O-fouten %" PRIu32 " | stilste rms %d dBFS, hoogste piek %d dBFS\n",
           got, frames, s1.cap_overruns - s0.cap_overruns, s1.tx_blocks - s0.tx_blocks,
           s1.rx_blocks - s0.rx_blocks, s1.io_errors - s0.io_errors,
           (int)min_rms.db, (int)max_peak.db);
}

/* ---- public ------------------------------------------------------------- */

void BringupB3_print_menu(void) {
    printf("=== STAP B3 (opnemen) =======================================================\n");
    printf("  SW4 ingedrukt houden = opnemen (max 2,0 s), loslaten = afspelen\n");
    printf("  [l] 2 s opnemen + afspelen    [o] idem via Opus 36 kbps (B4-kwaliteit)\n");
    printf("  [s] bron wisselen             [v] 5 s VU-meter (zonder afspelen)\n");
    printf("============================================================================\n");
}

void BringupB3_init(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3) {
    assert(ctx != NULL);
    assert(b3 != NULL);
    EspPsramCaptureArena_Owned *pa = ctx->psram_capture;

    printf("========================================================================\n");
    printf("  UHURA INTERCOM - ESP32 BRING-UP STAP B3 (MICROFOON & OPNEMEN)\n");
    printf("========================================================================\n");

    AudioDsp_init(&b3->dsp, (VolumePercent){ .pct = 100U });
    LoopbackRecorder_init(&pa->recorder);
    const CodecError eerr = OpusEncoder_init(&pa->encoder, (OpusEncoderConfigParams){
        .bitrate     = { .bps = UHURA_DEFAULT_BITRATE_BPS },
        .fec_mode    = FEC_ENABLED,
        .cpu_profile = ENCODER_PROFILE_MCU_SPEECH_FAST
    });
    const CodecError derr = OpusDecoder_init(&pa->decoder);
    b3->codec_ready = (eerr == CODEC_OK) && (derr == CODEC_OK);
    printf("\n[B3.1] Opus encoder/decoder (PSRAM): %s (enc %d, dec %d)\n",
           b3->codec_ready ? "OK" : "FOUT", (int)eerr, (int)derr);

    /* --- A3.0: per-slot mic detection --- */
    printf("\n[B3.2] Microfoondetectie (%u ms, GPIO13 pull-down, pre-gain +%u dB):\n",
           (unsigned)B3_DETECT_MS, (unsigned)ctx->board->mic_pre_gain.db);
    SlotDetection det[2];
    detect_mics(ctx, det);
    for (uint32_t slot = 0U; slot < 2U; ++slot) {
        printf("  - %-20s : %s (%" PRIu32 "/%" PRIu32 " blokken actief, piek %d dBFS @ 0 dB)\n",
               (slot == 0U) ? "U7 links (LR=GND)" : "U8 rechts (LR=3V3)",
               det[slot].present ? "MICROFOON" : "LEEG",
               det[slot].active_blocks, det[slot].total_blocks,
               (int)peak24_to_dbfs(det[slot].peak24).db);
    }
    b3->source = det[0].present ? MIC_SOURCE_I2S_LEFT
               : det[1].present ? MIC_SOURCE_I2S_RIGHT
               : MIC_SOURCE_SYNTH_TONE;
    AudioI2s_set_mic_source(&ctx->rt->audio_i2s, b3->source);
    printf("  - Gekozen bron   : %s\n", source_name(b3->source));

    /* --- A3.0: 2 s capture health run (no playback) --- */
    printf("\n[B3.3] Capture-gezondheid 2,0 s (omgevingsgeluid na HPF+AGC):\n");
    vu_meter(ctx, b3, B3_HEALTH_FRAMES, 25U);

    b3->is_initialized = true;
}

NODISCARD bool BringupB3_handle_key(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3,
                                    ConsoleKey key) {
    assert(ctx != NULL);
    assert(b3 != NULL);
    switch (key.ch) {
        case 'l': case 'L':
            record_and_play(ctx, b3, RECORD_FIXED_2S, PLAYBACK_DIRECT);
            return true;
        case 'o': case 'O':
            record_and_play(ctx, b3, RECORD_FIXED_2S, PLAYBACK_VIA_OPUS);
            return true;
        case 's': case 'S':
            b3->source = (b3->source == MIC_SOURCE_SYNTH_TONE) ? MIC_SOURCE_I2S_LEFT
                       : (b3->source == MIC_SOURCE_I2S_LEFT)   ? MIC_SOURCE_I2S_RIGHT
                       : MIC_SOURCE_SYNTH_TONE;
            AudioI2s_set_mic_source(&ctx->rt->audio_i2s, b3->source);
            printf("  Bron: %s\n", source_name(b3->source));
            return true;
        case 'v': case 'V':
            printf("\n  VU-meter 5 s, bron: %s\n", source_name(b3->source));
            vu_meter(ctx, b3, B3_VU_FRAMES, 10U);
            return true;
        default:
            return false;
    }
}

void BringupB3_on_sw4_pressed(BringupTaskContext_Owned *ctx, B3Capture_Owned *b3) {
    assert(ctx != NULL);
    assert(b3 != NULL);
    record_and_play(ctx, b3, RECORD_HOLD_SW4, PLAYBACK_DIRECT);
}
