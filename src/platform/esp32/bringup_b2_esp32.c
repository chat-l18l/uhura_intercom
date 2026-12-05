#include "platform/esp32/bringup_esp32.h"

#include "core/duplex_gate.h"
#include "core/tone_synth.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include <inttypes.h>
#include <stdio.h>

/* =========================================================================
 * Step B2a — Clock First, PDN# Release, Shared I2C Scan & TAS5805M Readback
 *
 *   1. Supply check (VDD_ADC) + AMP_FAULT# level
 *   2. I2C bus up, scan #1 with PDN# LOW   (expect: amp NOT visible)
 *   3. I2S0 duplex start (zeros) + proof that BCLK/DMA really runs
 *   4. PDN# HIGH (only if the clock proof passed), wait 15 ms
 *   5. I2C scan #2                          (expect: amp at 0x2C..0x2F)
 *   6. Attach, Book0/Page0, DIE_ID + register snapshot (expect: DEEP SLEEP)
 *   7. PDN# proof: marker 0x31 in DIG_VOL -> PDN# LOW/HIGH -> must read 0x30
 *      again, proving GPIO33 really resets/powers down the amp (A2.4 safe state)
 *
 * Step B2b (only if every B2a check passed) — first sound:
 *   8. Datasheet §7.5.3.1 start-up: Hi-Z (DSP on) -> 5 ms -> FAULTZ pin ->
 *      volume at the supply ceiling (USB-C: 25 % = -24 dB) -> FAULT_CLEAR -> PLAY
 *   9. Readback: PLAY, FS_MON = 48 kHz, BCLK ratio 64, no faults, FAULT# high
 *  10. 1.0 s 440 Hz at -6 dBFS with 5 ms fades (core ToneSynth) via the SPSC
 *      ring; verifies exactly 50 audio blocks and no mid-tone underrun
 *  Afterwards SW4 replays the tone; live supervision shuts the amp down
 *  (Hi-Z -> 6 ms -> PDN# LOW) on any fault or I2C error (A2.4: no reboot).
 *
 * Step B2c — interactive UART menu (115200 baud, keys via flash_com.ps1):
 *   [c] UHURA incoming-call chime through core DuplexGate (same code path as
 *       the B4 intercom; 5 ms fades)   [4] 440 Hz 1.0 s   [+]/[-] volume 5 %
 *   steps, clamped to the supply ceiling   [m] soft mute toggle   [f] status
 *   [x] I2C fault injection -> safe state without reboot   [r] amp restart
 *   [h] help.  SW4 plays the chime.
 * ========================================================================= */

enum {
    B2_SCAN_PROBE_TIMEOUT_MS   = 10U,
    B2_CLOCK_PROOF_MS          = 200U, /* ~10 blocks of 20 ms */
    B2_CLOCK_PROOF_MIN_BLOCKS  = 5U,
    B2_TONE_FREQ_HZ            = 440U,
    B2_TONE_DURATION_MS        = 1000U,
    B2_TONE_FADE_MS            = 5U,
    B2_TONE_PEAK_Q15           = 16384U, /* -6 dBFS */
    B2_TONE_FRAMES             = B2_TONE_DURATION_MS / UHURA_FRAME_DURATION_MS,
    B2_RING_TARGET_FILL        = 4U,     /* 80 ms queued ahead of the audio task */
    B2_PRODUCER_PERIOD_MS      = 5U,
    B2_PRODUCER_MAX_ITERATIONS = 2000U,  /* 10 s hard bound on the producer loop */
    B2_DRAIN_MS                = 60U,    /* Last audio block + one zero block */
    B2_CHIME_FRAMES            = 7U,     /* 140 ms incoming-call chime = 7 x 20 ms */
    B2_VOLUME_STEP_PCT         = 5U,
    B2_FAULT_INJECT_COUNT      = 2U      /* 1st: supervision read, 2nd: Hi-Z write */
};

/* Stage B3 reuses this whole B2 flow; it skips the boot tone and adds capture */
static const bool k_stage_b3_capture =
#if defined(CONFIG_UHURA_STAGE_B3_INPUT_CAPTURE) || defined(CONFIG_UHURA_STAGE_B4_FULL_INTERCOM)
    true;
#else
    false;
#endif

static const bool k_stage_b4_intercom =
#if defined(CONFIG_UHURA_STAGE_B4_FULL_INTERCOM)
    true;
#else
    false;
#endif

typedef enum {
    BOOT_TONE_PLAY = 0,
    BOOT_TONE_SKIP = 1
} BootToneMode;

typedef enum {
    VOLUME_STEP_DOWN = 0,
    VOLUME_STEP_UP   = 1
} VolumeStepDir;

typedef enum {
    SOUND_TEST_TONE_440 = 0,
    SOUND_CHIME_INCOMING
} SoundKind;

/* Sound generators of the bring-up task (pure core logic, task-local state) */
typedef struct {
    ToneSynth_Owned  tone;
    DuplexGate_Owned gate;
} SoundSources_Owned;

static const int16_t k_silence_frame[UHURA_SAMPLES_PER_FRAME] = {0};

static_assert((uint32_t)B2_RING_TARGET_FILL < (uint32_t)UHURA_SPSC_RING_CAPACITY,
              "Producer target must fit the ring");
static_assert((uint32_t)B2_TONE_FRAMES * (uint32_t)UHURA_FRAME_DURATION_MS == (uint32_t)B2_TONE_DURATION_MS,
              "Tone must be a whole number of 20 ms frames");

typedef struct {
    bool supply_ok;
    bool i2c_bus_ok;
    bool clock_ok;
    bool amp_found;
    bool die_id_ok;
    bool reset_default_ok;
    bool deep_sleep_ok;
    bool fault_pin_idle;
    bool pdn_reset_proven;
    bool amp_acks_while_pdn_low; /* Informational: measured, not a pass/fail criterion */
} B2aVerdict;

NODISCARD static const char *pass_fail(bool ok) {
    return ok ? "PASS" : "FAIL";
}

NODISCARD static const char *supply_label(PowerSupplyKind kind) {
    switch (kind) {
        case POWER_SOURCE_UNDER_UVLO:  return "TE LAAG (< 4.4V UVLO)";
        case POWER_SOURCE_USB_LIMITED: return "USB-C (volume later begrensd op 25%)";
        case POWER_SOURCE_EXTERNAL_DC: return "EXTERNE DC ADAPTER";
        case POWER_SOURCE_UNKNOWN:
        default:                       return "geen sensor";
    }
}

static void print_scan(const char *label, const I2cScanResult *scan) {
    assert(label != NULL);
    assert(scan != NULL);
    printf("  - %s: %u apparaat/apparaten", label, (unsigned)scan->count);
    for (uint8_t i = 0U; i < scan->count; ++i) {
        const I2cAddr7 a = scan->found[i];
        printf("%s0x%02X%s", (i == 0U) ? " -> " : ", ", (unsigned)a.addr7,
               Tas5805m_is_candidate_addr(a) ? " (TAS5805M?)" : "");
    }
    printf("%s\n", scan->truncated ? " (+ meer, lijst afgekapt)" : "");
}

static void print_stats(const char *label, AudioI2sStats st) {
    printf("  - %s: TX %" PRIu32 " blokken (%" PRIu32 " stilte) | RX %" PRIu32
           " blokken | I/O-fouten %" PRIu32 "\n",
           label, st.tx_blocks, st.tx_silence_blocks, st.rx_blocks, st.io_errors);
}

static void print_snapshot(const Tas5805mRegSnapshot *s) {
    assert(s != NULL);
    const Tas5805mPowerState ps = Tas5805m_decode_power_state(s->power_state);
    printf("  - DIE_ID         (0x67) = 0x%02X  (verwacht 0x%02X)\n",
           (unsigned)s->die_id.val, (unsigned)TAS5805M_DIE_ID_EXPECTED);
    printf("  - POWER_STATE    (0x68) = 0x%02X  -> %s\n",
           (unsigned)s->power_state.val, Tas5805m_power_state_name(ps));
    printf("  - DEVICE_CTRL_2  (0x03) = 0x%02X\n", (unsigned)s->device_ctrl_2.val);
    printf("  - SAP_CTRL1      (0x33) = 0x%02X\n", (unsigned)s->sap_ctrl1.val);
    printf("  - FS_MON         (0x37) = 0x%02X\n", (unsigned)s->fs_mon.val);
    printf("  - BCK_MON        (0x38) = 0x%02X\n", (unsigned)s->bck_mon.val);
    printf("  - CLKDET_STATUS  (0x39) = 0x%02X\n", (unsigned)s->clkdet_status.val);
    printf("  - DIG_VOL_CTL    (0x4C) = 0x%02X\n", (unsigned)s->dig_vol.val);
    printf("  - AUTOMUTE_STATE (0x69) = 0x%02X\n", (unsigned)s->automute_state.val);
    printf("  - CHAN_FAULT     (0x70) = 0x%02X\n", (unsigned)s->chan_fault.val);
    printf("  - GLOBAL_FAULT1  (0x71) = 0x%02X\n", (unsigned)s->global_fault1.val);
    printf("  - GLOBAL_FAULT2  (0x72) = 0x%02X\n", (unsigned)s->global_fault2.val);
    printf("  - OT_WARNING     (0x73) = 0x%02X\n", (unsigned)s->ot_warning.val);
    if (Tas5805m_snapshot_has_fault(s)) {
        printf("  ! Fault-bits gezet. Verwacht voor FAULT_CLEAR; wissen gebeurt in Stap B2b.\n");
    }
}

static void enter_safe_state(BringupTaskContext_Owned *ctx, const char *reason) {
    assert(ctx != NULL);
    assert(reason != NULL);
    Tas5805mAmp_shutdown(&ctx->rt->amp); /* Hi-Z (best effort) -> 6 ms -> PDN# LOW */
    printf("  ! VEILIGE STAND: %s -> Hi-Z + PDN# (GPIO%d) LAAG, versterker uit. Geen reboot.\n",
           reason, (int)ctx->board->amp_pdn_pin.pin);
}

/* Writes a harmless marker (DIG_VOL -0.5 dB) in DEEP SLEEP, pulses PDN# LOW for
 * 15 ms and checks the register fell back to its reset value. Amp stays silent. */
NODISCARD static bool prove_pdn_resets_amp(BringupTaskContext_Owned *ctx, I2cAddr7 addr) {
    assert(ctx != NULL);
    Tas5805mAmp_Owned *amp = &ctx->rt->amp;
    const I2cRegVal marker = { .val = TAS5805M_PDN_PROBE_DIG_VOL };

    printf("\n[B2.6] PDN#-bewijs (versterker blijft stil):\n");
    I2cRegVal before = {0};
    AmpError err = Tas5805mAmp_write_reg(amp, TAS5805M_REG_DIG_VOL_CTL, marker);
    if (err == AMP_OK) {
        err = Tas5805mAmp_read_reg(amp, TAS5805M_REG_DIG_VOL_CTL, &before);
    }
    if (err != AMP_OK || before.val != marker.val) {
        printf("  ! Marker schrijven/teruglezen mislukt (fout %d, gelezen 0x%02X)\n",
               (int)err, (unsigned)before.val);
        enter_safe_state(ctx, "PDN#-bewijs: marker faalde");
        return false;
    }
    printf("  - DIG_VOL marker : 0x%02X geschreven en teruggelezen\n", (unsigned)before.val);

    Tas5805mAmp_force_power_down(amp);
    vTaskDelay(pdMS_TO_TICKS(TAS5805M_PDN_SETTLE_MS));
    const bool acks_low = I2cBus_probe_addr(&ctx->rt->i2c_bus, addr,
                                            (DurationMs){ .ms = B2_SCAN_PROBE_TIMEOUT_MS }) == I2C_BUS_OK;
    printf("  - PDN# LAAG      : I2C-adres 0x%02X %s\n", (unsigned)addr.addr7,
           acks_low ? "antwoordt (I2C-blok blijft gevoed)" : "antwoordt NIET");

    I2cRegVal after = {0};
    err = Tas5805mAmp_release_power_down(amp);
    if (err == AMP_OK) {
        err = Tas5805mAmp_attach(amp, (Tas5805mAttachParams){ .bus = &ctx->rt->i2c_bus, .addr = addr });
    }
    if (err == AMP_OK) {
        err = Tas5805mAmp_read_reg(amp, TAS5805M_REG_DIG_VOL_CTL, &after);
    }
    if (err != AMP_OK) {
        printf("  ! Herstart na PDN#-puls mislukt (fout %d)\n", (int)err);
        enter_safe_state(ctx, "PDN#-bewijs: herstart faalde");
        return false;
    }
    const bool reset_seen = (after.val == TAS5805M_RESET_DIG_VOL);
    printf("  - Na PDN# HOOG   : DIG_VOL = 0x%02X -> %s\n", (unsigned)after.val,
           reset_seen ? "terug op reset-waarde 0x30: GPIO33 schakelt de chip echt uit"
                      : "marker overleefde PDN#: GPIO33 reset de chip NIET!");
    if (!reset_seen) {
        enter_safe_state(ctx, "PDN# heeft geen effect");
    }
    return reset_seen;
}

NODISCARD static B2aVerdict run_step_b2a(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    const BoardDescriptor    *board = ctx->board;
    EspInternalRuntime_Owned *rt    = ctx->rt;
    B2aVerdict v = {0};

    printf("\n");
    printf("========================================================================\n");
    printf("  UHURA INTERCOM - ESP32 BRING-UP STAP B2a (KLOK, I2C-SCAN & TAS5805M)\n");
    printf("========================================================================\n");
    printf("  Board Profiel : %s\n", board->name);
    printf("  Versterker blijft in DEEP SLEEP: er komt in B2a GEEN geluid uit.\n");

    /* --- [B2.1] Supply & fault line --- */
    PowerSenseReading pwr = {0};
    const BoardHalError pwr_err = PowerSense_read(&rt->power_sense, &pwr);
    v.supply_ok = (pwr_err == BOARD_HAL_OK) && (pwr.source_kind != POWER_SOURCE_UNDER_UVLO);
    printf("\n[B2.1] Voeding:\n");
    printf("  - VDD            : %" PRIu32 " mV -> %s\n", pwr.vdd_mv.mv, supply_label(pwr.source_kind));

    const AmpError amp_init_err = Tas5805mAmp_init(&rt->amp, board);
    if (amp_init_err != AMP_OK) {
        printf("  ! Board heeft geen TAS5805M (fout %d): B2a niet van toepassing.\n", (int)amp_init_err);
        return v;
    }
    printf("  - AMP_FAULT#     : %s (voor PDN#)\n",
           Tas5805mAmp_fault_pin_asserted(&rt->amp) ? "LAAG (actief!)" : "HOOG (rust)");

    /* --- [B2.2] I2C bus + scan with PDN# still LOW --- */
    const DurationMs probe_timeout = { .ms = B2_SCAN_PROBE_TIMEOUT_MS };
    printf("\n[B2.2] I2C-bus (SDA=GPIO%d, SCL=GPIO%d, %" PRIu32 " Hz, interne pull-ups %s):\n",
           (int)board->i2c_sda.pin, (int)board->i2c_scl.pin, board->i2c_clock.hz,
           board->i2c_enable_internal_pullups ? "AAN" : "UIT");
    const I2cBusError bus_err = I2cBus_init(&rt->i2c_bus, board);
    v.i2c_bus_ok = (bus_err == I2C_BUS_OK);
    if (!v.i2c_bus_ok) {
        printf("  ! I2cBus_init fout %d: B2a stopt hier, PDN# blijft LAAG.\n", (int)bus_err);
        return v;
    }
    I2cScanResult scan = {0};
    (void)I2cBus_scan(&rt->i2c_bus, probe_timeout, &scan);
    print_scan("Scan #1 (PDN# LAAG)", &scan);
    I2cAddr7 ignored = {0};
    v.amp_acks_while_pdn_low = Tas5805m_pick_addr(&scan, board->expected_amp_addr, &ignored);
    if (v.amp_acks_while_pdn_low) {
        printf("  - Let op: TAS5805M antwoordt al op I2C terwijl PDN# LAAG is (zie B2.6).\n");
    }

    /* --- [B2.3] I2S0 clock first (zeros), prove the DMA really runs --- */
    printf("\n[B2.3] I2S0 full-duplex (BCLK=GPIO%d, WS=GPIO%d, DOUT=GPIO%d, DIN=GPIO%d, 48 kHz, APLL):\n",
           (int)board->i2s_bclk.pin, (int)board->i2s_ws.pin, (int)board->i2s_dout.pin,
           (int)board->i2s_din.pin);
    SpscPcmRing_init(&ctx->sram_audio->playback_ring);
    SpscPcmRing_init(&ctx->sram_audio->capture_ring);
    AudioI2sError i2s_err = AudioI2s_init(&rt->audio_i2s, (AudioI2sInitParams){
        .board         = board,
        .playback_ring = &ctx->sram_audio->playback_ring,
        .capture_ring  = &ctx->sram_audio->capture_ring
    });
    if (i2s_err == AUDIO_I2S_OK) {
        i2s_err = AudioI2s_start(&rt->audio_i2s);
    }
    if (i2s_err != AUDIO_I2S_OK) {
        printf("  ! AudioI2s fout %d: geen klok -> PDN# blijft LAAG.\n", (int)i2s_err);
        return v;
    }
    vTaskDelay(pdMS_TO_TICKS(B2_CLOCK_PROOF_MS));
    const AudioI2sStats st = AudioI2s_stats(&rt->audio_i2s);
    print_stats("Na 200 ms", st);
    const bool rx_ok = !OptGpioPin_is_present(board->i2s_din) ||
                       (st.rx_blocks >= B2_CLOCK_PROOF_MIN_BLOCKS);
    v.clock_ok = (st.tx_blocks >= B2_CLOCK_PROOF_MIN_BLOCKS) && rx_ok && (st.io_errors == 0U);
    printf("  - Klokbewijs     : %s (verwacht ~10 blokken TX en RX, 0 fouten)\n", pass_fail(v.clock_ok));
    if (!v.clock_ok) {
        printf("  ! Geen stabiele I2S-klok: PDN# wordt NIET vrijgegeven.\n");
        return v;
    }

    /* --- [B2.4] PDN# HIGH -> DEEP SLEEP, scan #2 --- */
    printf("\n[B2.4] PDN# (GPIO%d) -> HOOG, %u ms wachten:\n",
           (int)board->amp_pdn_pin.pin, (unsigned)TAS5805M_PDN_SETTLE_MS);
    if (Tas5805mAmp_release_power_down(&rt->amp) != AMP_OK) {
        enter_safe_state(ctx, "GPIO-fout bij PDN#");
        return v;
    }
    (void)I2cBus_scan(&rt->i2c_bus, probe_timeout, &scan);
    print_scan("Scan #2 (PDN# HOOG)", &scan);
    I2cAddr7 amp_addr = {0};
    v.amp_found = Tas5805m_pick_addr(&scan, board->expected_amp_addr, &amp_addr);
    if (!v.amp_found) {
        enter_safe_state(ctx, "geen TAS5805M op 0x2C..0x2F");
        return v;
    }
    printf("  - TAS5805M adres : 0x%02X (board-profiel verwacht 0x%02X%s)\n",
           (unsigned)amp_addr.addr7, (unsigned)board->expected_amp_addr.addr7,
           (amp_addr.addr7 == board->expected_amp_addr.addr7) ? "" : " -> PROFIEL AANPASSEN");

    /* --- [B2.5] Attach, DIE_ID & register snapshot --- */
    printf("\n[B2.5] TAS5805M registers (Book 0 / Page 0):\n");
    const AmpError att_err = Tas5805mAmp_attach(&rt->amp, (Tas5805mAttachParams){
        .bus  = &rt->i2c_bus,
        .addr = amp_addr
    });
    Tas5805mRegSnapshot snap = {0};
    const AmpError snap_err = (att_err == AMP_OK)
                                  ? Tas5805mAmp_read_snapshot(&rt->amp, &snap)
                                  : att_err;
    if (snap_err != AMP_OK) {
        printf("  ! I2C-fout %d bij uitlezen.\n", (int)snap_err);
        enter_safe_state(ctx, "I2C-uitleesfout");
        return v;
    }
    print_snapshot(&snap);
    v.die_id_ok        = Tas5805m_is_expected_die_id(snap.die_id);
    v.reset_default_ok = Tas5805m_snapshot_is_reset_default(&snap);
    v.deep_sleep_ok    = Tas5805m_decode_power_state(snap.power_state) == TAS5805M_POWER_DEEP_SLEEP;
    v.fault_pin_idle   = !Tas5805mAmp_fault_pin_asserted(&rt->amp);
    printf("  - AMP_FAULT#     : %s (na PDN#)\n", v.fault_pin_idle ? "HOOG (rust)" : "LAAG (actief!)");

    v.pdn_reset_proven = prove_pdn_resets_amp(ctx, amp_addr);
    return v;
}

NODISCARD static bool print_verdict(B2aVerdict v) {
    const bool all_ok = v.supply_ok && v.i2c_bus_ok && v.clock_ok && v.amp_found &&
                        v.die_id_ok && v.reset_default_ok && v.deep_sleep_ok &&
                        v.fault_pin_idle && v.pdn_reset_proven;
    printf("\n------------------------------------------------------------------------\n");
    printf("  Voeding boven UVLO              : %s\n", pass_fail(v.supply_ok));
    printf("  I2C-bus init                    : %s\n", pass_fail(v.i2c_bus_ok));
    printf("  I2S-klok + DMA loopt (TX/RX)    : %s\n", pass_fail(v.clock_ok));
    printf("  Amp gevonden na PDN# HOOG       : %s\n", pass_fail(v.amp_found));
    printf("  DIE_ID = 0x00 (TAS5805M)        : %s\n", pass_fail(v.die_id_ok));
    printf("  Reset-defaults 0x10/0x02/0x30   : %s\n", pass_fail(v.reset_default_ok));
    printf("  POWER_STATE = DEEP SLEEP        : %s\n", pass_fail(v.deep_sleep_ok));
    printf("  AMP_FAULT# in rust              : %s\n", pass_fail(v.fault_pin_idle));
    printf("  PDN# (GPIO33) reset bewezen     : %s\n", pass_fail(v.pdn_reset_proven));
    printf("  (info) I2C-ACK bij PDN# LAAG    : %s\n", v.amp_acks_while_pdn_low ? "ja" : "nee");
    printf("========================================================================\n");
    printf("  STAP B2a EINDOORDEEL : %s\n", all_ok ? "ALLE CHECKS GESLAAGD (PASS)" : "FOUT GEVONDEN!");
    printf("========================================================================\n\n");
    return all_ok;
}

/* ------------------------------------------------------------------------- */
/* Step B2b                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t pushed_frames;
    uint32_t audio_blocks;     /* Non-zero blocks the audio task sent to I2S */
    uint32_t audio_to_silence; /* 1 = clean end, > 1 = underrun gap mid-tone */
    uint32_t io_errors;
} SoundPlaybackReport;

typedef struct {
    bool play_ok;
    bool volume_ok;
    bool fs_48k_ok;
    bool bclk_64_ok;
    bool no_faults;
    bool fault_pin_idle;
    bool tone_blocks_ok;
    bool tone_no_underrun;
} B2bVerdict;

NODISCARD static ToneParams b2_test_tone(void) {
    return (ToneParams){
        .freq     = { .hz = (uint16_t)B2_TONE_FREQ_HZ },
        .duration = { .ms = B2_TONE_DURATION_MS },
        .fade     = { .ms = B2_TONE_FADE_MS },
        .peak     = { .q15 = (uint16_t)B2_TONE_PEAK_Q15 }
    };
}

NODISCARD static uint32_t sound_expected_frames(SoundKind kind) {
    return (kind == SOUND_CHIME_INCOMING) ? (uint32_t)B2_CHIME_FRAMES : (uint32_t)B2_TONE_FRAMES;
}

NODISCARD static const char *sound_name(SoundKind kind) {
    return (kind == SOUND_CHIME_INCOMING) ? "UHURA-chime (G5->C6, 140 ms)" : "440 Hz testtoon (1,0 s)";
}

static void sound_start(SoundSources_Owned *src, SoundKind kind) {
    if (kind == SOUND_CHIME_INCOMING) {
        DuplexGate_trigger_incoming_chime(&src->gate);
        assert(DuplexGate_is_chime_active(&src->gate));
    } else {
        const ToneSynthError terr = ToneSynth_start(&src->tone, b2_test_tone());
        assert(terr == TONE_SYNTH_OK);
        (void)terr;
    }
}

NODISCARD static bool sound_is_active(const SoundSources_Owned *src, SoundKind kind) {
    return (kind == SOUND_CHIME_INCOMING) ? DuplexGate_is_chime_active(&src->gate)
                                          : ToneSynth_is_active(&src->tone);
}

/* Renders the next 20 ms into a valid owned frame */
static void sound_render(SoundSources_Owned *src, SoundKind kind, PcmFrame_Owned *frame) {
    PcmFrame_init_silence(frame); /* Valid owned frame before lending it out */
    if (kind == SOUND_CHIME_INCOMING) {
        int16_t mic_scratch[UHURA_SAMPLES_PER_FRAME];
        const PcmMonoSlice_Loaned silence = {
            .samples = k_silence_frame, .frames = { .count = UHURA_SAMPLES_PER_FRAME }
        };
        const bool mic_hot = DuplexGate_process_frame(&src->gate, (DuplexAudioFrameParams){
            .far_end_speaker_in = silence,
            .near_end_mic_in    = silence,
            .speaker_out        = PcmFrame_loan_mut(frame),
            .tx_mic_out         = { .samples = mic_scratch,
                                    .frames  = { .count = UHURA_SAMPLES_PER_FRAME } }
        });
        assert(!mic_hot); /* A chime never opens the microphone */
        (void)mic_hot;
    } else {
        (void)ToneSynth_render(&src->tone, PcmFrame_loan_mut(frame));
    }
}

/* Producer side of the playback SPSC ring: keeps ~80 ms queued until the sound
 * is fully rendered, then waits for the audio task to drain the ring. */
NODISCARD static SoundPlaybackReport play_sound(BringupTaskContext_Owned *ctx,
                                                SoundSources_Owned       *src,
                                                SoundKind                 kind) {
    assert(ctx != NULL);
    assert(src != NULL);
    SpscPcmRing_Owned *ring = &ctx->sram_audio->playback_ring;
    const AudioI2sStats before = AudioI2s_stats(&ctx->rt->audio_i2s);
    SoundPlaybackReport rep = {0};

    sound_start(src, kind);
    for (uint32_t it = 0U; it < B2_PRODUCER_MAX_ITERATIONS; ++it) {
        while (sound_is_active(src, kind) &&
               SpscPcmRing_available_slots(ring).count < B2_RING_TARGET_FILL) {
            PcmFrame_Owned frame;
            sound_render(src, kind, &frame);
            const RingStatus rs = SpscPcmRing_push_move(ring, &frame);
            assert(rs == RING_OK); /* Fill target < capacity: can never be full */
            (void)rs;
            ++rep.pushed_frames;
        }
        if (!sound_is_active(src, kind) && SpscPcmRing_available_slots(ring).count == 0U) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(B2_PRODUCER_PERIOD_MS));
    }
    vTaskDelay(pdMS_TO_TICKS(B2_DRAIN_MS));

    const AudioI2sStats after = AudioI2s_stats(&ctx->rt->audio_i2s);
    /* Counted at pop time (same moment as the silence counter): race-free */
    rep.audio_blocks     = after.tx_audio_blocks - before.tx_audio_blocks;
    rep.audio_to_silence = after.audio_to_silence - before.audio_to_silence;
    rep.io_errors        = after.io_errors - before.io_errors;
    return rep;
}

NODISCARD static bool sound_report_ok(SoundPlaybackReport rep, SoundKind kind) {
    const uint32_t expected = sound_expected_frames(kind);
    return (rep.pushed_frames == expected) && (rep.audio_blocks == expected) &&
           (rep.audio_to_silence == 1U) && (rep.io_errors == 0U);
}

static void print_sound_report(SoundPlaybackReport rep, SoundKind kind) {
    const uint32_t expected = sound_expected_frames(kind);
    printf("  - Frames gemaakt : %" PRIu32 " (verwacht %" PRIu32 ")\n", rep.pushed_frames, expected);
    printf("  - Audio-blokken  : %" PRIu32 " naar I2S (verwacht %" PRIu32 ")\n",
           rep.audio_blocks, expected);
    printf("  - Audio->stilte  : %" PRIu32 " (1 = schoon einde, >1 = onderbreking!)\n",
           rep.audio_to_silence);
    printf("  - I/O-fouten     : %" PRIu32 "  -> %s\n", rep.io_errors,
           pass_fail(sound_report_ok(rep, kind)));
}

NODISCARD static bool run_step_b2b(BringupTaskContext_Owned *ctx, SoundSources_Owned *src,
                                   BootToneMode tone_mode) {
    assert(ctx != NULL);
    EspInternalRuntime_Owned *rt = ctx->rt;
    B2bVerdict v = {0};

    printf("========================================================================\n");
    printf("  UHURA INTERCOM - ESP32 BRING-UP STAP B2b (PLAY & 440 Hz TESTTOON)\n");
    printf("========================================================================\n");

    /* --- [B2.7] Datasheet start-up to PLAY at the supply volume ceiling --- */
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&rt->power_sense, &pwr);
    const Tas5805mVolumeRequest vol = {
        .requested = pwr.recommended_max_volume, /* Start exactly at the safe ceiling */
        .ceiling   = pwr.recommended_max_volume
    };
    const I2cRegVal expected_vol = Tas5805m_volume_to_dig_vol(vol);
    printf("\n[B2.7] Hi-Z (DSP aan) -> 5 ms -> FAULTZ-pin -> volume -> FAULT_CLEAR -> PLAY:\n");
    printf("  - Voeding        : %" PRIu32 " mV -> plafond %u%% (DIG_VOL 0x%02X = -%u.%u dB)\n",
           pwr.vdd_mv.mv, (unsigned)vol.ceiling.pct, (unsigned)expected_vol.val,
           (unsigned)((expected_vol.val - TAS5805M_DIG_VOL_0DB) / 2U),
           (unsigned)(((expected_vol.val - TAS5805M_DIG_VOL_0DB) % 2U) * 5U));

    const AmpError perr = Tas5805mAmp_start_play(&rt->amp, vol);
    if (perr != AMP_OK) {
        printf("  ! Tas5805mAmp_start_play fout %d\n", (int)perr);
        enter_safe_state(ctx, "PLAY niet bereikt");
        return false;
    }
    Tas5805mRegSnapshot snap = {0};
    if (Tas5805mAmp_read_snapshot(&rt->amp, &snap) != AMP_OK) {
        enter_safe_state(ctx, "I2C-fout na PLAY");
        return false;
    }
    v.play_ok        = Tas5805m_decode_power_state(snap.power_state) == TAS5805M_POWER_PLAY;
    v.volume_ok      = snap.dig_vol.val == expected_vol.val;
    v.fs_48k_ok      = Tas5805m_fs_is_48k(&snap);
    v.bclk_64_ok     = Tas5805m_bclk_ratio(&snap) == 64U;
    v.no_faults      = !Tas5805m_snapshot_has_fault(&snap);
    v.fault_pin_idle = !Tas5805mAmp_fault_pin_asserted(&rt->amp);
    print_snapshot(&snap);
    printf("  - Gedetecteerd   : fs %s, BCLK-ratio %u (verwacht 48 kHz / 64)\n",
           v.fs_48k_ok ? "48 kHz" : "FOUT", (unsigned)Tas5805m_bclk_ratio(&snap));
    printf("  - AMP_FAULT#     : %s (nu FAULTZ-uitgang)\n",
           v.fault_pin_idle ? "HOOG (rust)" : "LAAG (FAULT!)");
    if (!v.play_ok || !v.no_faults || !v.fault_pin_idle) {
        enter_safe_state(ctx, "fault of verkeerde state na PLAY");
        return false;
    }

    /* --- [B2.8] First sound: 1.0 s 440 Hz with 5 ms fades --- */
    printf("\n[B2.8] 440 Hz, 1,0 s, -6 dBFS, 5 ms fades (luister naar de speaker!):\n");
    if (tone_mode == BOOT_TONE_SKIP) {
        printf("  - Overgeslagen in stap B3 (toon blijft beschikbaar via [4]).\n");
        v.tone_blocks_ok   = true;
        v.tone_no_underrun = true;
    } else {
        const SoundPlaybackReport rep = play_sound(ctx, src, SOUND_TEST_TONE_440);
        print_sound_report(rep, SOUND_TEST_TONE_440);
        v.tone_blocks_ok   = (rep.pushed_frames == B2_TONE_FRAMES) &&
                             (rep.audio_blocks == B2_TONE_FRAMES) && (rep.io_errors == 0U);
        v.tone_no_underrun = (rep.audio_to_silence == 1U);
    }

    const bool all_ok = v.play_ok && v.volume_ok && v.fs_48k_ok && v.bclk_64_ok &&
                        v.no_faults && v.fault_pin_idle && v.tone_blocks_ok && v.tone_no_underrun;
    printf("\n------------------------------------------------------------------------\n");
    printf("  POWER_STATE = PLAY              : %s\n", pass_fail(v.play_ok));
    printf("  DIG_VOL = plafond (0x%02X)        : %s\n", (unsigned)expected_vol.val, pass_fail(v.volume_ok));
    printf("  FS_MON = 48 kHz                 : %s\n", pass_fail(v.fs_48k_ok));
    printf("  BCLK-ratio = 64                 : %s\n", pass_fail(v.bclk_64_ok));
    printf("  Geen fault-bits                 : %s\n", pass_fail(v.no_faults));
    printf("  AMP_FAULT# (FAULTZ) in rust     : %s\n", pass_fail(v.fault_pin_idle));
    printf("  50 toonblokken, 0 I/O-fouten    : %s\n", pass_fail(v.tone_blocks_ok));
    printf("  Geen onderbreking in de toon    : %s\n", pass_fail(v.tone_no_underrun));
    printf("========================================================================\n");
    printf("  STAP B2b EINDOORDEEL : %s\n", all_ok ? "ALLE CHECKS GESLAAGD (PASS)" : "FOUT GEVONDEN!");
    printf("  Luister: zuivere toon, GEEN tik bij begin/einde, GEEN plop bij PLAY.\n");
    printf("========================================================================\n\n");
    return all_ok;
}

/* Live supervision: every 5 s re-reads POWER_STATE/faults over I2C. An I2C
 * failure (e.g. unplugged bus), a fault bit, FAULT# LOW or leaving PLAY shuts
 * the amp down once and keeps running (A2.4: no reboot loop). */
static void live_tick(BringupTaskContext_Owned *ctx) {
    EspInternalRuntime_Owned *rt = ctx->rt;
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&rt->power_sense, &pwr);
    const AudioI2sStats st = AudioI2s_stats(&rt->audio_i2s);
    const int64_t now_s = esp_timer_get_time() / 1000000LL;

    if (!rt->amp.is_powered) {
        printf("[B2 LIVE %4" PRId64 "s] VDD=%" PRIu32 " mV | TX=%" PRIu32 " RX=%" PRIu32
               " err=%" PRIu32 " | AMP UIT (PDN# LAAG)\n",
               now_s, pwr.vdd_mv.mv, st.tx_blocks, st.rx_blocks, st.io_errors);
        return;
    }

    Tas5805mRegSnapshot snap = {0};
    const AmpError err = Tas5805mAmp_read_snapshot(&rt->amp, &snap);
    if (err != AMP_OK) {
        printf("[B2 LIVE %4" PRId64 "s] I2C-fout %d (NACKs: %" PRIu32 ")\n",
               now_s, (int)err, rt->amp.dev.nack_count);
        enter_safe_state(ctx, "I2C-bewaking faalde");
        return;
    }
    const bool fault_pin = Tas5805mAmp_fault_pin_asserted(&rt->amp);
    const Tas5805mPowerState ps = Tas5805m_decode_power_state(snap.power_state);
    printf("[B2 LIVE %4" PRId64 "s] VDD=%" PRIu32 " mV | TX=%" PRIu32 " RX=%" PRIu32
           " err=%" PRIu32 " | %s | FAULT 0x%02X/0x%02X/0x%02X | FAULT#=%s\n",
           now_s, pwr.vdd_mv.mv, st.tx_blocks, st.rx_blocks, st.io_errors,
           Tas5805m_power_state_name(ps),
           (unsigned)snap.chan_fault.val, (unsigned)snap.global_fault1.val,
           (unsigned)snap.global_fault2.val, fault_pin ? "LAAG" : "hoog");
    if (rt->amp.is_playing &&
        (Tas5805m_snapshot_has_fault(&snap) || fault_pin || ps != TAS5805M_POWER_PLAY)) {
        enter_safe_state(ctx, "fault of state-verlies tijdens PLAY");
    }
}

/* ------------------------------------------------------------------------- */
/* Step B2c: interactive UART menu                                            */
/* ------------------------------------------------------------------------- */

static void print_menu(void) {
    printf("\n=== STAP B2c MENU (toets + geen Enter nodig) ===============================\n");
    printf("  [c] UHURA-chime        [4] 440 Hz 1,0 s      [+]/[-] volume 5%% stap\n");
    printf("  [m] mute aan/uit       [f] status & registers\n");
    printf("  [x] I2C-fout injecteren (A2.4)    [r] versterker herstarten   [h] help\n");
    printf("  Knop SW4 = %s\n", k_stage_b3_capture ? "opnemen (zie STAP B3)" : "UHURA-chime");
    printf("============================================================================\n");
}

static void print_volume(const Tas5805mAmp_Owned *amp) {
    const I2cRegVal code = Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
        .requested = amp->volume, .ceiling = amp->ceiling });
    if (code.val == TAS5805M_DIG_VOL_MUTE) {
        printf("  Volume %u%% (plafond %u%%) -> DIG_VOL 0x%02X = mute\n",
               (unsigned)amp->volume.pct, (unsigned)amp->ceiling.pct, (unsigned)code.val);
        return;
    }
    const unsigned half_db = (unsigned)(code.val - TAS5805M_DIG_VOL_0DB);
    printf("  Volume %u%% (plafond %u%%) -> DIG_VOL 0x%02X = -%u.%u dB%s\n",
           (unsigned)amp->volume.pct, (unsigned)amp->ceiling.pct, (unsigned)code.val,
           half_db / 2U, (half_db % 2U) * 5U,
           (amp->volume.pct >= amp->ceiling.pct) ? "  [plafond bereikt]" : "");
}

static void menu_play(BringupTaskContext_Owned *ctx, SoundSources_Owned *src, SoundKind kind) {
    if (!ctx->rt->amp.is_playing) {
        printf("  Versterker staat uit: eerst [r].\n");
        return;
    }
    printf("  %s%s:\n", sound_name(kind),
           (ctx->rt->amp.mute == AMP_MUTED) ? " (MUTE actief: onhoorbaar)" : "");
    print_sound_report(play_sound(ctx, src, kind), kind);
}

static void menu_volume_step(BringupTaskContext_Owned *ctx, VolumeStepDir dir) {
    Tas5805mAmp_Owned *amp = &ctx->rt->amp;
    if (!amp->is_playing) {
        printf("  Versterker staat uit: eerst [r].\n");
        return;
    }
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&ctx->rt->power_sense, &pwr);
    uint32_t pct = amp->volume.pct;
    if (dir == VOLUME_STEP_UP) {
        pct += B2_VOLUME_STEP_PCT;
    } else {
        pct = (pct > B2_VOLUME_STEP_PCT) ? (pct - B2_VOLUME_STEP_PCT) : 0U;
    }
    const VolumePercent ceiling = pwr.recommended_max_volume;
    const uint32_t clamped = (pct > ceiling.pct) ? ceiling.pct : pct;
    const AmpError err = Tas5805mAmp_set_volume(amp, (Tas5805mVolumeRequest){
        .requested = { .pct = (uint8_t)clamped },
        .ceiling   = ceiling
    });
    if (err != AMP_OK) {
        printf("  ! Volume schrijven faalde (fout %d)\n", (int)err);
        enter_safe_state(ctx, "I2C-fout bij volume");
        return;
    }
    print_volume(amp);
}

static void menu_toggle_mute(BringupTaskContext_Owned *ctx) {
    Tas5805mAmp_Owned *amp = &ctx->rt->amp;
    if (!amp->is_playing) {
        printf("  Versterker staat uit: eerst [r].\n");
        return;
    }
    const AmpMuteState next = (amp->mute == AMP_MUTED) ? AMP_UNMUTED : AMP_MUTED;
    if (Tas5805mAmp_set_mute(amp, next) != AMP_OK) {
        enter_safe_state(ctx, "I2C-fout bij mute");
        return;
    }
    printf("  %s (DEVICE_CTRL_2 = 0x%02X, zachte ramp in de chip)\n",
           (next == AMP_MUTED) ? "MUTE AAN" : "MUTE UIT",
           (unsigned)((next == AMP_MUTED) ? TAS5805M_CTRL2_PLAY_MUTED : TAS5805M_CTRL2_PLAY));
}

static void menu_status(BringupTaskContext_Owned *ctx) {
    EspInternalRuntime_Owned *rt = ctx->rt;
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&rt->power_sense, &pwr);
    const AudioI2sStats st = AudioI2s_stats(&rt->audio_i2s);
    printf("\n[f] STATUS\n");
    printf("  - VDD            : %" PRIu32 " mV -> %s\n", pwr.vdd_mv.mv, supply_label(pwr.source_kind));
    printf("  - Audio          : TX %" PRIu32 " (stilte %" PRIu32 ") | RX %" PRIu32
           " | audio->stilte %" PRIu32 " | I/O-fouten %" PRIu32 "\n",
           st.tx_blocks, st.tx_silence_blocks, st.rx_blocks, st.audio_to_silence, st.io_errors);
    printf("  - I2C NACKs amp  : %" PRIu32 "\n", rt->amp.dev.nack_count);
    if (!rt->amp.is_powered || !rt->amp.is_attached) {
        printf("  - Versterker     : UIT (PDN# LAAG)\n");
        return;
    }
    print_volume(&rt->amp);
    printf("  - Mute           : %s\n", (rt->amp.mute == AMP_MUTED) ? "AAN" : "uit");
    Tas5805mRegSnapshot snap = {0};
    if (Tas5805mAmp_read_snapshot(&rt->amp, &snap) != AMP_OK) {
        enter_safe_state(ctx, "I2C-fout bij status");
        return;
    }
    print_snapshot(&snap);
    printf("  - Gedetecteerd   : fs %s, BCLK-ratio %u | AMP_FAULT# %s\n",
           Tas5805m_fs_is_48k(&snap) ? "48 kHz" : "FOUT", (unsigned)Tas5805m_bclk_ratio(&snap),
           Tas5805mAmp_fault_pin_asserted(&rt->amp) ? "LAAG (FAULT!)" : "hoog");
}

static void menu_inject_fault(BringupTaskContext_Owned *ctx) {
#if defined(CONFIG_UHURA_I2C_FAULT_INJECTION)
    if (!ctx->rt->amp.is_attached) {
        printf("  Versterker staat al uit.\n");
        return;
    }
    printf("\n[x] A2.4-test: volgende %u I2C-transfers naar de versterker falen.\n",
           (unsigned)B2_FAULT_INJECT_COUNT);
    I2cDevice_inject_faults(&ctx->rt->amp.dev, (I2cFaultCount){ .count = (uint8_t)B2_FAULT_INJECT_COUNT });
    live_tick(ctx); /* Run the normal supervision immediately: it must detect it */
    printf("  -> %s. Firmware draait door (geen reboot). Herstel met [r].\n",
           ctx->rt->amp.is_powered ? "FOUT: versterker nog aan!" : "PASS: versterker veilig uit");
#else
    (void)ctx;
    printf("  Fout-injectie niet meegecompileerd (CONFIG_UHURA_I2C_FAULT_INJECTION).\n");
#endif
}

static void menu_restart_amp(BringupTaskContext_Owned *ctx) {
    EspInternalRuntime_Owned *rt = ctx->rt;
    Tas5805mAmp_Owned *amp = &rt->amp;
    if (amp->is_powered) {
        printf("  Versterker draait al.\n");
        return;
    }
#if defined(CONFIG_UHURA_I2C_FAULT_INJECTION)
    I2cDevice_inject_faults(&amp->dev, (I2cFaultCount){ .count = 0U }); /* Fault "repaired" */
#endif
    printf("\n[r] Herstart: PDN# HOOG -> DIE_ID -> Hi-Z -> volume -> PLAY\n");
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&rt->power_sense, &pwr);
    const VolumePercent keep = amp->volume;
    AmpError err = Tas5805mAmp_release_power_down(amp);
    if (err == AMP_OK) {
        err = Tas5805mAmp_attach(amp, (Tas5805mAttachParams){ .bus = &rt->i2c_bus, .addr = amp->dev.addr });
    }
    if (err == AMP_OK && !Tas5805m_is_expected_die_id(amp->die_id)) {
        err = AMP_ERR_STATE;
    }
    if (err == AMP_OK) {
        err = Tas5805mAmp_start_play(amp, (Tas5805mVolumeRequest){
            .requested = keep, .ceiling = pwr.recommended_max_volume });
    }
    if (err != AMP_OK) {
        printf("  ! Herstart faalde (fout %d)\n", (int)err);
        enter_safe_state(ctx, "herstart faalde");
        return;
    }
    printf("  PASS: versterker terug in PLAY zonder reboot.\n");
    print_volume(amp);
}

static void handle_key(BringupTaskContext_Owned *ctx, SoundSources_Owned *src, ConsoleKey key) {
    switch (key.ch) {
        case 'c': case 'C': menu_play(ctx, src, SOUND_CHIME_INCOMING); break;
        case '4':           menu_play(ctx, src, SOUND_TEST_TONE_440);  break;
        case '+': case '=': menu_volume_step(ctx, VOLUME_STEP_UP);   break;
        case '-': case '_': menu_volume_step(ctx, VOLUME_STEP_DOWN); break;
        case 'm': case 'M': menu_toggle_mute(ctx);        break;
        case 'f': case 'F': menu_status(ctx);             break;
        case 'x': case 'X': menu_inject_fault(ctx);       break;
        case 'r': case 'R': menu_restart_amp(ctx);        break;
        case 'h': case 'H': case '?': print_menu();       break;
        case '\r': case '\n': case ' ':                   break;
        default:
            printf("  Onbekende toets '%c' -> [h] voor help\n",
                   (key.ch >= ' ' && key.ch <= '~') ? key.ch : '?');
            break;
    }
}

[[noreturn]] void BringupB2_run(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->board != NULL);
    assert(ctx->rt != NULL);
    assert(ctx->sram_audio != NULL);

    SoundSources_Owned sources;
    ToneSynth_init(&sources.tone);
    DuplexGate_init(&sources.gate, (DuplexGateConfigParams){
        .hangover_frames = { .count = UHURA_DEFAULT_HANGOVER_FRAMES },
        .chime_mode      = CHIME_ENABLED
    });

    B3Capture_Owned b3 = {0};
    B4Network_Owned b4 = {0};

    const ConsoleUartError cerr = ConsoleUart_init(&ctx->rt->console);
    if (cerr != CONSOLE_UART_OK) {
        printf("[WARN] UART-console init fout %d: menu niet beschikbaar\n", (int)cerr);
    }

    const B2aVerdict v = run_step_b2a(ctx);
    const bool b2a_ok = print_verdict(v);
    if (b2a_ok) {
        if (run_step_b2b(ctx, &sources, k_stage_b3_capture ? BOOT_TONE_SKIP : BOOT_TONE_PLAY)) {
            if (k_stage_b3_capture) {
                BringupB3_init(ctx, &b3);
            }
            if (k_stage_b4_intercom) {
                BringupB4_init(ctx, &b4);
                BringupB5_init(ctx);
            }
            print_menu();
            if (k_stage_b3_capture) {
                BringupB3_print_menu();
            }
            if (k_stage_b4_intercom) {
                BringupB4_print_menu();
                BringupB5_print_menu();
            }
        }
    } else {
        printf("  Stap B2b overgeslagen: eerst alle B2a-checks groen.\n\n");
    }

    PttButtonState prev_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
    uint32_t tick_counter   = 0U;

    /* Supervision main loop: device lifetime, paced at 20 ms */
    /* Stage B4: start the live intercom right away when Wi-Fi is configured */
    if (b4.is_initialized && ctx->rt->identity.config.has_wifi) {
        (void)BringupB4_intercom_start(ctx);
    }

    for (;;) {
        /* B4b: while the intercom runs it owns SW4 (PTT), every key and the audio paths */
        const bool intercom = k_stage_b4_intercom && BringupB4_intercom_is_active(ctx);

        const PttButtonState cur_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
        if (!intercom && cur_btn != prev_btn) {
            printf("[%" PRId64 " ms] KNOP SW4: %s\n", esp_timer_get_time() / 1000LL,
                   (cur_btn == PTT_PRESSED) ? ">>> INGEDRUKT <<<" : "LOSGELATEN");
            if (cur_btn == PTT_PRESSED) {
                if (b3.is_initialized) {
                    BringupB3_on_sw4_pressed(ctx, &b3); /* B3: push-to-record */
                } else {
                    menu_play(ctx, &sources, SOUND_CHIME_INCOMING);
                }
            }
        }
        prev_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);

        ConsoleKey key = {0};
        if (ConsoleUart_poll_key(&ctx->rt->console, &key)) {
            if (intercom) {
                BringupB4_intercom_handle_key(ctx, &b4, key);
            } else if (b4.is_initialized && (key.ch == 'T')) {
                (void)BringupB4_intercom_start(ctx);
            } else {
                /* Most specific stage first: B4 owns [F] (wipe) before B2's [f] (status) */
                const bool b5_done = BringupB5_handle_key(ctx, key);
                const bool b4_done = !b5_done && b4.is_initialized && BringupB4_handle_key(ctx, &b4, key);
                const bool b3_done = !b5_done && !b4_done && b3.is_initialized && BringupB3_handle_key(ctx, &b3, key);
                if (!b5_done && !b4_done && !b3_done) {
                    handle_key(ctx, &sources, key);
                }
                if (key.ch == 'h' || key.ch == 'H' || key.ch == '?') {
                    if (b3.is_initialized) {
                        BringupB3_print_menu();
                    }
                    if (b4.is_initialized) {
                        BringupB4_print_menu();
                        BringupB5_print_menu();
                    }
                }
            }
        }
        if (b4.is_initialized) {
            BringupB4_poll(ctx, &b4);
        }
        if (!intercom) {
            BringupB5_poll(ctx); /* B5c moves the panel into the intercom loop */
        }

        ++tick_counter;
        if (tick_counter >= BRINGUP_STATUS_TICKS) {
            tick_counter = 0U;
            live_tick(ctx);
            if (intercom) {
                BringupB4_intercom_status(ctx);
            }
        }
        if (intercom) {
            BringupB4_intercom_iteration(ctx); /* Paced by the 20 ms I2S mic block */
        } else {
            vTaskDelay(pdMS_TO_TICKS(BRINGUP_POLL_PERIOD_MS));
        }
    }
}
