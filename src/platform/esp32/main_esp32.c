#include "core/crypto_identity.h"
#include "platform/esp32/bringup_esp32.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* =========================================================================
 * Critical System Invariant #3 (AGENTS.md):
 * Strict SRAM vs. Mapped PSRAM Hardware Memory Partitioning!
 *
 * 1. Real-time SPSC audio rings (~61.4 KB) & FreeRTOS task stacks MUST reside
 *    in internal SRAM (.dram0.bss) so NVS SPI-flash writes never pause audio.
 * 2. Large non-ISR contexts (IntercomCore_Owned ~325 KB) reside in mapped
 *    external PSRAM (EXT_RAM_BSS_ATTR -> 0x3F800000..0x3FBFFFFF on ESP32).
 * ========================================================================= */

enum {
    BRINGUP_BENCH_FRAMES = 50U /* 50 * 20 ms = 1.0 second full speech test */
};

/* Single compile-time stage switch (Kconfig UHURA_BRINGUP_STAGE). Both stage
 * paths are always compiled so B1 never bit-rots while B2+ is active. */
static const bool k_stage_b2_sound_chip =
#if defined(CONFIG_UHURA_STAGE_B2_SOUND_CHIP) || defined(CONFIG_UHURA_STAGE_B3_INPUT_CAPTURE) || \
    defined(CONFIG_UHURA_STAGE_B4_FULL_INTERCOM)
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

/* Top-level arenas: unannotated static lands in internal SRAM (.dram0.bss, 0 Flash cost!),
 * while EXT_RAM_BSS_ATTR places the large ~606 KB core arena in mapped PSRAM (0x3F800000). */
static EspSramAudioArena_Owned            s_sram_audio;
static EspInternalRuntime_Owned           s_internal_rt;
EXT_RAM_BSS_ATTR static EspPsramAppArena_Owned s_psram_app;
EXT_RAM_BSS_ATTR static EspPsramCaptureArena_Owned s_psram_capture; /* Step B3 */
EXT_RAM_BSS_ATTR static EspPsramMessagesArena_Owned s_psram_messages; /* Messages phase 1 (~1.2 MB) */

static BringupTaskContext_Owned s_task_ctx;

/* Deterministic integer 440 Hz sine table (48 kHz -> 109-sample approximate period, Q14) */
static void fill_test_voice_frame_440hz(PcmFrame_Owned *out_frame) {
    assert(out_frame != NULL);
    /* 12-step symmetric triangle/sine-like speech-band test wave (~500 Hz, peak 12000) */
    static const int16_t k_wave_96[24] = {
            0,  3106,  6000,  8485, 10392, 11591,
        12000, 11591, 10392,  8485,  6000,  3106,
            0, -3106, -6000, -8485,-10392,-11591,
       -12000,-11591,-10392, -8485, -6000, -3106
    };
    for (uint32_t i = 0U; i < UHURA_SAMPLES_PER_FRAME; ++i) {
        out_frame->samples[i] = k_wave_96[i % 24U];
    }
    out_frame->is_valid = true;
}

NODISCARD static MonotonicTimeUs esp_monotonic_now(void) {
    const int64_t raw_us = esp_timer_get_time();
    return (MonotonicTimeUs){ .us = (raw_us > 0) ? (uint64_t)raw_us : 0ULL };
}

static const char *power_kind_label(PowerSupplyKind kind) {
    switch (kind) {
        case POWER_SOURCE_UNDER_UVLO:  return "TE LAAG (< 4.4V UVLO - versterker blijft UIT)";
        case POWER_SOURCE_USB_LIMITED: return "USB-C VOEDING (~5V -> Max Volume veilig op 25%)";
        case POWER_SOURCE_EXTERNAL_DC: return "EXTERNE DC ADAPTER (>= 6V -> Volledig bereik)";
        case POWER_SOURCE_UNKNOWN:
        default:                       return "Geen spanningsdeler op dit board";
    }
}

static void run_step_b1_diagnostics(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    const BoardDescriptor *board = ctx->board;

    printf("\n");
    printf("========================================================================\n");
    printf("  UHURA INTERCOM — ESP32 HARDWARE BRING-UP STAP B1 (BOOT & ZELFTEST)\n");
    printf("========================================================================\n");
    printf("  Board Profiel : %s\n", board->name);
    printf("  MCU Module    : %s\n", board->mcu_module);

    /* --- [A1.1] Chip Revision & Flash Inspection --- */
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    const unsigned rev_major = chip_info.revision / 100U;
    const unsigned rev_minor = chip_info.revision % 100U;

    uint32_t flash_bytes = 0U;
    (void)esp_flash_get_size(NULL, &flash_bytes);

    printf("\n[B1.1] Silicon & Flash Inspectie:\n");
    printf("  - Cores         : %u (Silicon Revisie v%u.%u)\n",
           (unsigned)chip_info.cores, rev_major, rev_minor);
    printf("  - Flash Grootte : %" PRIu32 " MB (%" PRIu32 " bytes)\n",
           flash_bytes / (1024U * 1024U), flash_bytes);
    printf("  - Amp PDN# Pin  : GPIO%d -> FYSIEK LAAG GEHOUDEN (100%% stil)\n",
           (int)board->amp_pdn_pin.pin);

    /* --- [A1.2] SRAM vs. Mapped PSRAM Proof (Invariant #3) --- */
    const bool psram_ready     = esp_psram_is_initialized();
    const size_t psram_total   = psram_ready ? esp_psram_get_size() : 0U;
    const bool sram_ok         = esp_ptr_internal(ctx->sram_audio);
    const bool stack_sram_ok   = esp_ptr_internal(&sram_ok);
    const bool psram_arena_ok  = esp_ptr_external_ram(ctx->psram_app);

    const size_t free_sram     = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t free_dma_sram = heap_caps_get_free_size(MALLOC_CAP_DMA);
    const size_t free_psram    = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    printf("\n[B1.2] Geheugenscheiding Bewijs (AGENTS.md Invariant #3):\n");
    printf("  - PSRAM Actief          : %s (%zu KB totaal)\n",
           psram_ready ? "JA" : "NEE", psram_total / 1024U);
    printf("  - SpscPcmRing Arena     : %p (%zu bytes) -> Internal SRAM : %s\n",
           (const void *)ctx->sram_audio, sizeof(*ctx->sram_audio),
           sram_ok ? "PASS" : "FAIL!");
    printf("  - Task Stack (32 KB)    : %p -> Internal SRAM : %s\n",
           (const void *)&sram_ok, stack_sram_ok ? "PASS" : "FAIL!");
    printf("  - IntercomCore Arena    : %p (%zu KB) -> Mapped PSRAM  : %s\n",
           (const void *)ctx->psram_app, sizeof(*ctx->psram_app) / 1024U,
           psram_arena_ok ? "PASS" : "FAIL!");
    printf("  - Vrije Interne SRAM    : %zu KB (waarvan DMA-capable: %zu KB)\n",
           free_sram / 1024U, free_dma_sram / 1024U);
    printf("  - Vrije Externe PSRAM   : %zu KB\n", free_psram / 1024U);

    assert(sram_ok && "SpscPcmRing MUST live in internal SRAM!");
    assert(stack_sram_ok && "Audio/Core task stack MUST live in internal SRAM!");
    assert(psram_arena_ok && "IntercomCore arena MUST live in mapped external PSRAM!");

    SpscPcmRing_init(&ctx->sram_audio->capture_ring);
    SpscPcmRing_init(&ctx->sram_audio->playback_ring);

    /* --- [A1.3] Supply Voltage (VDD_ADC GPIO36) & Fault Line Check --- */
    PowerSenseReading pwr = {0};
    const BoardHalError pwr_err = PowerSense_read(&ctx->rt->power_sense, &pwr);
    int fault_pin_level = -1;
    if (OptGpioPin_is_present(board->amp_fault_pin)) {
        fault_pin_level = gpio_get_level((gpio_num_t)board->amp_fault_pin.pin);
    }

    printf("\n[B1.3] Voeding & Hardware-Lijnen:\n");
    if (pwr_err == BOARD_HAL_OK && ctx->rt->power_sense.has_sensor) {
        printf("  - GPIO%d ADC Pin        : %" PRIu32 " mV (Kalibratie: %s)\n",
               (int)board->vdd_sense_adc_pin.pin,
               pwr.adc_pin_mv.mv,
               ctx->rt->power_sense.has_calibration ? "eFuse Actief" : "Lineair");
        printf("  - Gemeten PVDD / VDD    : %" PRIu32 ".%02" PRIu32 " V (%" PRIu32 " mV)\n",
               pwr.vdd_mv.mv / 1000U, (pwr.vdd_mv.mv % 1000U) / 10U, pwr.vdd_mv.mv);
        printf("  - Voedingsbron Diagnose : %s\n", power_kind_label(pwr.source_kind));
    } else {
        printf("  - Voedingssensor        : Niet aanwezig of leesfout (%d)\n", (int)pwr_err);
    }
    if (fault_pin_level >= 0) {
        printf("  - AMP_FAULT# (GPIO%d)   : %d (%s via R10 10k pull-up)\n",
               (int)board->amp_fault_pin.pin,
               fault_pin_level,
               (fault_pin_level == 1) ? "HOOG = R10 pull-up OK" : "LAAG");
    }

    /* --- [A1.4] Real-Time 20 ms Opus Fixed-Point + 'UHUR' v2 Crypto Benchmark --- */
    printf("\n[B1.4] Real-Time 20 ms Opus (Fixed-Point) + Monocypher AEAD Benchmark:\n");

    const IntercomConfigParams core_cfg = {
        .local_station   = { .id = 1U },
        .opus_bitrate    = { .bps = UHURA_DEFAULT_BITRATE_BPS },
        .fec_mode        = FEC_ENABLED,
        .encoder_profile = ENCODER_PROFILE_MCU_SPEECH_FAST,
        .jitter_prefetch = { .count = UHURA_DEFAULT_PREFETCH_SLOTS },
        .hangover_frames = { .count = UHURA_DEFAULT_HANGOVER_FRAMES },
        .chime_mode      = CHIME_DISABLED
    };
    CoreError cerr = IntercomCore_init(&ctx->psram_app->primary_core, core_cfg);
    assert(cerr == CORE_OK);

    const IntercomConfigParams peer_cfg = {
        .local_station   = { .id = 2U },
        .opus_bitrate    = { .bps = UHURA_DEFAULT_BITRATE_BPS },
        .fec_mode        = FEC_ENABLED,
        .encoder_profile = ENCODER_PROFILE_MCU_SPEECH_FAST,
        .jitter_prefetch = { .count = UHURA_DEFAULT_PREFETCH_SLOTS },
        .hangover_frames = { .count = UHURA_DEFAULT_HANGOVER_FRAMES },
        .chime_mode      = CHIME_DISABLED
    };
    cerr = IntercomCore_init(&ctx->psram_app->loopback_peer_core, peer_cfg);
    assert(cerr == CORE_OK);

    /* Hardware TRNG seed -> X25519 keypairs + BLAKE2b NodeCodes */
    EntropySeed32 seed_a = {0};
    EntropySeed32 seed_b = {0};
    esp_fill_random(seed_a.bytes, sizeof(seed_a.bytes));
    esp_fill_random(seed_b.bytes, sizeof(seed_b.bytes));

    NodeKeypair_Owned kp_a = CryptoIdentity_keypair_from_seed(seed_a);
    NodeKeypair_Owned kp_b = CryptoIdentity_keypair_from_seed(seed_b);
    EntropySeed32_wipe(&seed_a);
    EntropySeed32_wipe(&seed_b);

    const NodePublicKey pub_a     = kp_a.public_key;
    const NodeId        id_a      = kp_a.node_id;
    const NodePublicKey pub_b     = kp_b.public_key;
    const NodeId        id_b      = kp_b.node_id;
    const NodeCodeString code_str = CryptoIdentity_format_node_code(id_a);

    const BootSessionSalt salt_a = { .val = esp_random() };
    const BootSessionSalt salt_b = { .val = esp_random() };

    cerr = IntercomCore_enable_crypto(&ctx->psram_app->primary_core, &kp_a, salt_a);
    assert(cerr == CORE_OK);
    cerr = IntercomCore_enable_crypto(&ctx->psram_app->loopback_peer_core, &kp_b, salt_b);
    assert(cerr == CORE_OK);

    MonotonicTimeUs sim_time = { .us = 1000000ULL };
    StationId slot_on_a = {0};
    StationId slot_on_b = {0};

    cerr = IntercomCore_upsert_discovered_peer(
        &ctx->psram_app->primary_core,
        (DiscoveredPeerParams){
            .peer_node_id   = id_b,
            .peer_pubkey    = pub_b,
            .peer_boot_salt = salt_b,
            .station_name   = "LoopbackPeer",
            .now            = sim_time
        },
        &slot_on_a
    );
    assert(cerr == CORE_OK);

    cerr = IntercomCore_upsert_discovered_peer(
        &ctx->psram_app->loopback_peer_core,
        (DiscoveredPeerParams){
            .peer_node_id   = id_a,
            .peer_pubkey    = pub_a,
            .peer_boot_salt = salt_a,
            .station_name   = "LouderESP32",
            .now            = sim_time
        },
        &slot_on_b
    );
    assert(cerr == CORE_OK);

    IntercomCore_set_targets(
        &ctx->psram_app->primary_core,
        TargetPeerMask_from_station(slot_on_a)
    );
    IntercomCore_set_ptt(&ctx->psram_app->primary_core, PTT_PRESSED);

    fill_test_voice_frame_440hz(&ctx->sram_audio->synth_tx_frame);

    uint64_t tx_sum_us        = 0ULL;
    uint64_t tx_max_us        = 0ULL;
    uint64_t rx_sum_us        = 0ULL;
    uint64_t rx_max_us        = 0ULL;
    uint32_t speech_pkts      = 0U;
    uint16_t last_wire_bytes  = 0U;
    uint32_t non_silent_rx    = 0U;

    for (uint32_t f = 0U; f < BRINGUP_BENCH_FRAMES; ++f) {
        sim_time.us += 20000ULL;

        /* Measure TX: HPF + AGC + Opus 20ms Fixed-Point Encode + XChaCha20-Poly1305 Seal */
        const uint64_t t0 = (uint64_t)esp_timer_get_time();
        IntercomCore_tick_frame(
            &ctx->psram_app->primary_core,
            (IntercomTickParams){
                .mic_pcm = PcmFrame_loan(&ctx->sram_audio->synth_tx_frame),
                .now     = sim_time
            },
            &ctx->sram_audio->speaker_out_frame
        );
        const uint64_t t1 = (uint64_t)esp_timer_get_time();
        const uint64_t dt_tx = t1 - t0;
        tx_sum_us += dt_tx;
        if (dt_tx > tx_max_us) {
            tx_max_us = dt_tx;
        }

        /* Deliver sealed wire datagrams to RX peer & measure Unseal + Jitter + Opus Decode */
        const uint64_t r0 = (uint64_t)esp_timer_get_time();
        TxEnvelope_Owned env = {0};
        while (IntercomCore_pop_tx_move(&ctx->psram_app->primary_core, &env) == CORE_OK) {
            if (env.kind == PACKET_KIND_AUDIO) {
                ++speech_pkts;
                last_wire_bytes = env.datagram.len;
            }
            IntercomCore_on_rx_datagram(
                &ctx->psram_app->loopback_peer_core,
                (IntercomRxDatagramParams){
                    .raw_datagram  = WireDatagram_loan(&env.datagram),
                    .now           = sim_time,
                    .hinted_sender = slot_on_b
                }
            );
        }
        IntercomCore_tick_frame(
            &ctx->psram_app->loopback_peer_core,
            (IntercomTickParams){
                .mic_pcm = PcmFrame_loan(&ctx->sram_audio->synth_tx_frame),
                .now     = sim_time
            },
            &ctx->sram_audio->speaker_out_frame
        );
        const uint64_t r1 = (uint64_t)esp_timer_get_time();
        const uint64_t dt_rx = r1 - r0;
        rx_sum_us += dt_rx;
        if (dt_rx > rx_max_us) {
            rx_max_us = dt_rx;
        }

        for (uint32_t s = 0U; s < UHURA_SAMPLES_PER_FRAME; ++s) {
            if (ctx->sram_audio->speaker_out_frame.samples[s] > 500 ||
                ctx->sram_audio->speaker_out_frame.samples[s] < -500) {
                ++non_silent_rx;
                break;
            }
        }
    }

    IntercomCore_set_ptt(&ctx->psram_app->primary_core, PTT_RELEASED);

    const uint64_t tx_avg_us   = tx_sum_us / BRINGUP_BENCH_FRAMES;
    const uint64_t rx_avg_us   = rx_sum_us / BRINGUP_BENCH_FRAMES;
    const UBaseType_t stack_free_words = uxTaskGetStackHighWaterMark(NULL);
    const uint32_t stack_free_bytes    = (uint32_t)stack_free_words * (uint32_t)sizeof(StackType_t);
    const uint32_t stack_used_bytes    = BRINGUP_CORE_TASK_STACK_BYTES - stack_free_bytes;

    printf("  - TRNG NodeCode Test    : %s\n", code_str.chars);
    printf("  - Versleutelde Pakketten: %" PRIu32 " / %u (laatste pakket: %u bytes UDP payload)\n",
           speech_pkts, (unsigned)BRINGUP_BENCH_FRAMES, (unsigned)last_wire_bytes);
    printf("  - Gedecodeerde Frames   : %" PRIu32 " / %u hoorbare spraakframes (na 80ms prefetch)\n",
           non_silent_rx, (unsigned)BRINGUP_BENCH_FRAMES);
    printf("  - TX Tijd (Encode+AEAD) : gem. %4" PRIu64 " us | piek %4" PRIu64 " us  (%" PRIu64 ".%" PRIu64 "%% van 1 core)\n",
           tx_avg_us, tx_max_us,
           (tx_avg_us * 100ULL) / 20000ULL, ((tx_avg_us * 1000ULL) / 20000ULL) % 10ULL);
    printf("  - RX Tijd (AEAD+Decode) : gem. %4" PRIu64 " us | piek %4" PRIu64 " us  (%" PRIu64 ".%" PRIu64 "%% van 1 core)\n",
           rx_avg_us, rx_max_us,
           (rx_avg_us * 100ULL) / 20000ULL, ((rx_avg_us * 1000ULL) / 20000ULL) % 10ULL);
    printf("  - Piek Stack-Gebruik    : %" PRIu32 " B gebruikt / %" PRIu32 " B vrij (van 32768 B)\n",
           stack_used_bytes, stack_free_bytes);

    const bool bench_ok = (speech_pkts == BRINGUP_BENCH_FRAMES) &&
                          (non_silent_rx >= 40U) &&
                          (tx_max_us < 15000ULL) &&
                          (rx_max_us < 15000ULL);

    printf("\n========================================================================\n");
    printf("  STAP B1 EINDOORDEEL : %s\n", bench_ok ? "ALLE CHECKS GESLAAGD (PASS)" : "FOUT GEVONDEN!");
    printf("  Druk op SW4 (BOOT / GPIO%d) om de fysieke knop live te testen...\n",
           (int)board->onboard_ptt_pin.pin);
    printf("========================================================================\n\n");
}

static void bringup_core_task(void *arg) {
    BringupTaskContext_Owned *ctx = (BringupTaskContext_Owned *)arg;
    assert(ctx != NULL);

    if (k_stage_b2_sound_chip) {
        BringupB2_run(ctx); /* B2 and B3 share the amp/menu flow. Never returns */
    }

    run_step_b1_diagnostics(ctx);

    PttButtonState prev_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
    uint32_t tick_counter   = 0U;

    /* Continuous interactive GPIO0 button & VDD live monitor loop */
    for (;;) {
        const PttButtonState cur_btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
        if (cur_btn != prev_btn) {
            const MonotonicTimeUs now = esp_monotonic_now();
            printf("[%" PRIu64 " ms] KNOP SW4 (GPIO%d): %s\n",
                   now.us / 1000ULL,
                   (int)ctx->board->onboard_ptt_pin.pin,
                   (cur_btn == PTT_PRESSED) ? ">>> INGEDRUKT <<<" : "LOSGELATEN");
            prev_btn = cur_btn;
        }

        ++tick_counter;
        if (tick_counter >= BRINGUP_STATUS_TICKS) {
            tick_counter = 0U;
            PowerSenseReading pwr = {0};
            (void)PowerSense_read(&ctx->rt->power_sense, &pwr);
            const MonotonicTimeUs now = esp_monotonic_now();
            printf("[B1 LIVE %4" PRIu64 "s] VDD=%" PRIu32 " mV | SRAM vrij=%zu KB | SW4=%s\n",
                   now.us / 1000000ULL,
                   pwr.vdd_mv.mv,
                   heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U,
                   (cur_btn == PTT_PRESSED) ? "INGEDRUKT" : "open");
        }

        vTaskDelay(pdMS_TO_TICKS(BRINGUP_POLL_PERIOD_MS));
    }
}

void app_main(void);

void app_main(void) {
    const BoardDescriptor *board = BoardProfile_active();
    assert(board != NULL);

    const BoardHalError boot_err = BoardSafeBoot_init(&s_internal_rt.safe_boot, board);
    assert(boot_err == BOARD_HAL_OK);

    /* Step B4: identity FIRST, before ADC (PowerSense), I2S and Wi-Fi exist, so a new
     * key can use the SAR-ADC true-random source (bootloader_random_enable). */
    if (k_stage_b4_intercom) {
        const IdentityNvsError id_err = IdentityNvs_boot(&s_internal_rt.identity);
        printf("[B4] Identiteit: %s%s\n", IdentityNvs_error_text(id_err),
               s_internal_rt.identity.created_new_identity ? " (NIEUW aangemaakt)" : "");
    }

    const BoardHalError pwr_err = PowerSense_init(&s_internal_rt.power_sense, board);
    if (pwr_err != BOARD_HAL_OK) {
        printf("[WARN] PowerSense_init returned %d\n", (int)pwr_err);
    }

    s_task_ctx = (BringupTaskContext_Owned){
        .sram_audio = &s_sram_audio,
        .rt         = &s_internal_rt,
        .psram_app  = &s_psram_app,
        .psram_capture = &s_psram_capture,
        .psram_messages = &s_psram_messages,
        .board      = board
    };

    /* Spawn static task in internal SRAM pinned to Core 0 (zero heap allocation!) */
    TaskHandle_t h = xTaskCreateStaticPinnedToCore(
        bringup_core_task,
        "uhura_core",
        (uint32_t)(BRINGUP_CORE_TASK_STACK_BYTES / sizeof(StackType_t)),
        (void *)&s_task_ctx,
        5,
        s_internal_rt.core_task_stack,
        &s_internal_rt.core_task_tcb,
        /* B4: Wi-Fi + lwIP live on Core 0, so the intercom runs on Core 1 next to
         * the (light) I2S audio task. B1..B3 keep the original Core 0. */
        k_stage_b4_intercom ? 1 : 0
    );
    assert(h != NULL);
}
