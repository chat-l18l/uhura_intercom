#include "platform/esp32/bringup_esp32.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"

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
 * The output stage is never switched on in B2a: no RESET_CTRL, no Hi-Z/Play.
 * Any I2C failure after PDN# release forces PDN# LOW again (A2.4: no reboot).
 * ========================================================================= */

enum {
    B2_SCAN_PROBE_TIMEOUT_MS   = 10U,
    B2_CLOCK_PROOF_MS          = 200U, /* ~10 blocks of 20 ms */
    B2_CLOCK_PROOF_MIN_BLOCKS  = 5U
};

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
    Tas5805mAmp_force_power_down(&ctx->rt->amp);
    printf("  ! VEILIGE STAND: %s -> PDN# (GPIO%d) LAAG, versterker uit. Geen reboot.\n",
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
    AudioI2sError i2s_err = AudioI2s_init(&rt->audio_i2s, (AudioI2sInitParams){
        .board         = board,
        .playback_ring = &ctx->sram_audio->playback_ring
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

static void print_verdict(B2aVerdict v) {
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
    printf("  Luister: er hoort NU nog geen plop of ruis uit de speaker te komen.\n");
    printf("========================================================================\n\n");
}

/* Live supervision: every 5 s re-reads POWER_STATE/faults over I2C. An I2C
 * failure (e.g. unplugged bus) forces PDN# LOW once and keeps running (A2.4). */
static void live_tick(BringupTaskContext_Owned *ctx) {
    EspInternalRuntime_Owned *rt = ctx->rt;
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&rt->power_sense, &pwr);
    const AudioI2sStats st = AudioI2s_stats(&rt->audio_i2s);
    const int64_t now_s = esp_timer_get_time() / 1000000LL;

    if (!rt->amp.is_powered) {
        printf("[B2a LIVE %4" PRId64 "s] VDD=%" PRIu32 " mV | TX=%" PRIu32 " RX=%" PRIu32
               " err=%" PRIu32 " | AMP UIT (PDN# LAAG)\n",
               now_s, pwr.vdd_mv.mv, st.tx_blocks, st.rx_blocks, st.io_errors);
        return;
    }

    Tas5805mRegSnapshot snap = {0};
    const AmpError err = Tas5805mAmp_read_snapshot(&rt->amp, &snap);
    if (err != AMP_OK) {
        printf("[B2a LIVE %4" PRId64 "s] I2C-fout %d (NACKs: %" PRIu32 ")\n",
               now_s, (int)err, rt->amp.dev.nack_count);
        enter_safe_state(ctx, "I2C-bewaking faalde");
        return;
    }
    printf("[B2a LIVE %4" PRId64 "s] VDD=%" PRIu32 " mV | TX=%" PRIu32 " RX=%" PRIu32
           " err=%" PRIu32 " | %s | FAULT 0x%02X/0x%02X/0x%02X | FAULT#=%s\n",
           now_s, pwr.vdd_mv.mv, st.tx_blocks, st.rx_blocks, st.io_errors,
           Tas5805m_power_state_name(Tas5805m_decode_power_state(snap.power_state)),
           (unsigned)snap.chan_fault.val, (unsigned)snap.global_fault1.val,
           (unsigned)snap.global_fault2.val,
           Tas5805mAmp_fault_pin_asserted(&rt->amp) ? "LAAG" : "hoog");
}

[[noreturn]] void BringupB2_run(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->board != NULL);
    assert(ctx->rt != NULL);
    assert(ctx->sram_audio != NULL);

    const B2aVerdict v = run_step_b2a(ctx);
    print_verdict(v);

    PttButtonState prev_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
    uint32_t tick_counter   = 0U;

    /* Supervision main loop: device lifetime, paced at 20 ms */
    for (;;) {
        const PttButtonState cur_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
        if (cur_btn != prev_btn) {
            printf("[%" PRId64 " ms] KNOP SW4: %s (chime volgt in Stap B2c)\n",
                   esp_timer_get_time() / 1000LL,
                   (cur_btn == PTT_PRESSED) ? ">>> INGEDRUKT <<<" : "LOSGELATEN");
            prev_btn = cur_btn;
        }

        ++tick_counter;
        if (tick_counter >= BRINGUP_STATUS_TICKS) {
            tick_counter = 0U;
            live_tick(ctx);
        }
        vTaskDelay(pdMS_TO_TICKS(BRINGUP_POLL_PERIOD_MS));
    }
}
