#include "platform/esp32/bringup_esp32.h"

#include "esp_timer.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* =========================================================================
 * Step B5b: MCP23017 button panel + WS2812B status LEDs (bring-up only)
 *
 * - Boot: detect both, 300 ms lamp test (REQUIREMENTS 1.1: lamps within 0.25 s
 *   of the app start), then everything dark.
 * - [e] live test: every button event is printed; while a button is held the
 *   red MIC LED is on and that person's LED shows the TALKING colour.
 * - [E] LED walk (each LED white in turn) and a current measurement on LED 1
 *   (red, green, blue full, 5 s each) to replace the ASSUMED per-channel
 *   current in the board profile.
 * - Supervision every 1 s: IODIR read-back, reconfigure after a chip reset.
 *   An unreadable expander force-releases every held button (fail-safe).
 * ========================================================================= */

enum {
    B5_CHECK_TICKS       = 50U,  /* 50 x 20 ms = 1 s */
    B5_LAMP_TEST_MS      = 300U,
    B5_WALK_STEP_MS      = 500U,
    B5_MEASURE_STEP_MS   = 5000U
};

NODISCARD static CurrentUa led_budget(BringupTaskContext_Owned *ctx) {
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&ctx->rt->power_sense, &pwr);
    return (pwr.source_kind == POWER_SOURCE_EXTERNAL_DC) ? ctx->board->led_budget_dc
                                                          : ctx->board->led_budget_usb;
}

/* Renders the status; the chain is only written when the frame changed */
static void show_status(BringupTaskContext_Owned *ctx, PanelLedStatus status, LedBrightness brightness) {
    B5Panel_Owned *p = &ctx->rt->panel;
    if (!p->strip_ok) {
        return;
    }
    const PanelPalette palette = PanelPalette_default();
    LedFrame_Owned next;
    PanelLeds_render(&next, (PanelLedRenderParams){
        .layout = ctx->board->led_layout, .palette = &palette, .current = &ctx->board->led_current,
        .status = status, .brightness = brightness, .budget = p->budget
    });
    static_assert(sizeof(LedFrame_Owned) == (UHURA_PANEL_MAX_LEDS * 3U) + 1U, "No padding: memcmp is exact");
    if (p->frame_valid && (memcmp(&next, &p->frame, sizeof(next)) == 0)) {
        return;
    }
    p->frame = next;
    const LedStripError err = LedStrip_show(&p->strip, &p->frame);
    p->frame_valid = (err == LED_STRIP_OK);
    if ((err != LED_STRIP_OK) && !p->led_error_reported) {
        printf("[B5 LED] verzenden mislukt: %s (verdere fouten in de statusregel)\n", LedStripError_name(err));
        p->led_error_reported = true;
    }
}

static void show_dark(BringupTaskContext_Owned *ctx) {
    show_status(ctx, (PanelLedStatus){0}, ctx->board->led_brightness);
}

/* Red MIC-ON LED: the driver only writes OLAT when the value changes */
static void set_mic_led(BringupTaskContext_Owned *ctx, bool on) {
    B5Panel_Owned *p = &ctx->rt->panel;
    if (!p->panel_ok) {
        return;
    }
    const ExpanderPortBits olat = PanelPinMap_output_latch(ctx->board->panel_map,
                                                           (PanelOutputState){ .mic_on = on });
    if ((Mcp23017_write_latch(&p->mcp, olat) != MCP23017_OK) && !p->mic_led_error_reported) {
        printf("[B5 PANEEL] rode MIC-LED schrijven mislukt (welzijnsvenster blijft wel werken: besluit B)\n");
        p->mic_led_error_reported = true;
    }
}

static void print_pin_map(const PanelPinMap *map) {
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        const PanelButtonDef *b = &map->buttons[i];
        const uint8_t pin = b->pin.index;
        if (b->role == PANEL_BUTTON_ROLE_PERSON) {
            printf("  knop %u: GP%c%u -> persoon %u\n", (unsigned)(i + 1U), (pin < 8U) ? 'A' : 'B',
                   (unsigned)(pin % 8U), (unsigned)(b->person_channel + 1U));
        } else {
            printf("  knop %u: GP%c%u -> %s\n", (unsigned)(i + 1U), (pin < 8U) ? 'A' : 'B', (unsigned)(pin % 8U),
                   (b->role == PANEL_BUTTON_ROLE_MESSAGES) ? "berichten (kort = afspelen, 2 s = alles gezien)"
                                                           : "iedereen (All-Call)");
        }
    }
    const uint8_t led = map->mic_led_pin.index;
    printf("  rode MIC AAN-LED: GP%c%u (actief laag)\n", (led < 8U) ? 'A' : 'B', (unsigned)(led % 8U));
}

/* (Re)tries the expander; prints the outcome */
static void init_expander(BringupTaskContext_Owned *ctx) {
    B5Panel_Owned *p = &ctx->rt->panel;
    const BoardDescriptor *board = ctx->board;
    p->panel_ok = false;

    /* Debouncer first: the poll may feed it (also "lost") before the chip answers */
    if (!p->input.is_initialized && (PanelInput_init(&p->input, board->panel_map) != PANEL_MAP_OK)) {
        printf("  ! pintabel ongeldig\n");
        return;
    }

    Mcp23017Error err = MCP23017_OK;
    if (p->mcp.is_initialized) {
        /* Device already attached on the bus: reconfigure, never attach twice */
        err = (Mcp23017_check(&p->mcp) == MCP23017_CHECK_FAILED) ? MCP23017_ERR_IO : MCP23017_OK;
    } else {
        err = Mcp23017_init(&p->mcp, &ctx->rt->i2c_bus, board->panel_map, board->panel_expander_addr);
    }
    if (err != MCP23017_OK) {
        printf("  MCP23017 op 0x%02X: %s%s\n", (unsigned)board->panel_expander_addr.addr7,
               Mcp23017Error_name(err),
               (err == MCP23017_ERR_NOT_PRESENT) ? " -> paneel niet aangesloten, SW4 + UART blijven werken" : "");
        return;
    }
    p->panel_ok = true;
    printf("  MCP23017 op 0x%02X: GEVONDEN en ingesteld (IODIR 0x%04X teruggelezen, GPPU 0x%04X, OLAT 0x%04X)\n",
           (unsigned)board->panel_expander_addr.addr7, (unsigned)p->mcp.image.iodir.bits,
           (unsigned)p->mcp.image.gppu.bits, (unsigned)p->mcp.image.olat_idle.bits);
}

void BringupB5_init(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    B5Panel_Owned *p = &ctx->rt->panel;
    memset(p, 0, sizeof(*p));
    const BoardDescriptor *board = ctx->board;

    printf("========================================================================\n");
    printf("  UHURA INTERCOM - ESP32 BRING-UP STAP B5b (KNOPPENPANEEL & LEDS)\n");
    printf("========================================================================\n");

    if (board->panel_map == NULL) {
        printf("  Dit board heeft geen knoppenpaneel.\n");
    } else {
        const PanelMapError merr = PanelPinMap_validate(board->panel_map);
        printf("  Pintabel: %s\n", PanelMapError_name(merr));
        print_pin_map(board->panel_map);
        if (merr == PANEL_MAP_OK) {
            init_expander(ctx);
        }
    }

    p->budget = led_budget(ctx);
    const LedStripError serr = LedStrip_init(&p->strip, board);
    if (serr == LED_STRIP_OK) {
        p->strip_ok = true;
        const CurrentUa budget = p->budget;
        printf("  WS2812-keten: %u LEDs op GPIO%d, budget %" PRIu32 " mA, helderheid %u/255\n",
               (unsigned)p->strip.led_count, (int)board->led_strip_pin.pin, budget.ua / 1000U,
               (unsigned)board->led_brightness.level);
        printf("  LET OP: stroom per kleur (%" PRIu32 " mA) is een AANNAME tot [E] gemeten is.\n",
               board->led_current.per_channel_full.ua / 1000U);
        show_status(ctx, (PanelLedStatus){ .lamp_test = true }, board->led_brightness);
        set_mic_led(ctx, true);
        const CurrentUa est = LedFrame_estimate_current(&p->frame, &board->led_current);
        vTaskDelay(pdMS_TO_TICKS(B5_LAMP_TEST_MS));
        show_dark(ctx);
        set_mic_led(ctx, false);
        printf("  Lampentest %u ms: alle LEDs + rode LED aan (geschat %" PRIu32 " mA), daarna uit.\n",
               (unsigned)B5_LAMP_TEST_MS, est.ua / 1000U);
        printf("  (Zonder aangesloten LEDs is er niets te zien: het RMT-signaal staat wel op GPIO%d.)\n",
               (int)board->led_strip_pin.pin);
    } else {
        printf("  WS2812-keten: %s\n", LedStripError_name(serr));
    }
    p->is_initialized = true;
    printf("\n");
}

void BringupB5_print_menu(void) {
    printf("=== STAP B5b PANEEL =========================================================\n");
    printf("  [e] paneeltest aan/uit: knoppen live, rode LED + LED van die persoon volgen de knop\n");
    printf("  [E] LED-rondgang + stroommeting (LED 1: rood, groen, blauw elk 5 s vol)\n");
    printf("============================================================================\n");
}

static void print_events(BringupTaskContext_Owned *ctx, PanelButtonEvents ev) {
    const PanelPinMap *map = ctx->board->panel_map;
    const int64_t ms = esp_timer_get_time() / 1000LL;
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        const PanelButtonIndex bi = { .index = i };
        const bool pressed  = PanelButtonMask_contains(ev.pressed, bi);
        const bool released = PanelButtonMask_contains(ev.released, bi);
        if (!pressed && !released) {
            continue;
        }
        const PanelButtonDef *b = &map->buttons[i];
        char what[24];
        if (b->role == PANEL_BUTTON_ROLE_PERSON) {
            (void)snprintf(what, sizeof(what), "persoon %u", (unsigned)(b->person_channel + 1U));
        } else {
            (void)snprintf(what, sizeof(what), "%s",
                           (b->role == PANEL_BUTTON_ROLE_MESSAGES) ? "berichten" : "iedereen");
        }
        printf("[%" PRId64 " ms] KNOP %u (%s): %s\n", ms, (unsigned)(i + 1U), what,
               pressed ? ">>> INGEDRUKT <<<" : "LOS");
    }
}

/* LEDs during the live test: network on, held person buttons TALKING, others ONLINE */
static void show_live(BringupTaskContext_Owned *ctx, PanelButtonMask held) {
    const PanelPinMap *map = ctx->board->panel_map;
    uint16_t talking = 0U;
    bool any = false;
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        if (PanelButtonMask_contains(held, (PanelButtonIndex){ .index = i })) {
            any = true;
            if (map->buttons[i].role == PANEL_BUTTON_ROLE_PERSON) {
                talking = (uint16_t)(talking | (1U << map->buttons[i].person_channel));
            }
        }
    }
    show_status(ctx, (PanelLedStatus){
        .online = { .bits = 0x3FFFU }, .talking = { .bits = talking }, .network_up = true
    }, ctx->board->led_brightness);
    set_mic_led(ctx, any);
}

NODISCARD PanelButtonEvents BringupB5_sample(BringupTaskContext_Owned *ctx, bool *out_lost) {
    assert(ctx != NULL);
    assert(out_lost != NULL);
    B5Panel_Owned *p = &ctx->rt->panel;
    *out_lost = false;
    if (!p->is_initialized || !p->mcp.is_initialized || !p->input.is_initialized) {
        return (PanelButtonEvents){0}; /* No panel on this box */
    }

    ++p->ticks;
    if (p->ticks >= B5_CHECK_TICKS) {
        p->ticks  = 0U;
        p->budget = led_budget(ctx); /* USB <-> DC can change at run time */
        const Mcp23017CheckResult r = Mcp23017_check(&p->mcp);
        if (r == MCP23017_CHECK_RECONFIGURED) {
            printf("[B5 PANEEL] MCP23017 was gereset (spanningsdip/losgekoppeld): opnieuw ingesteld (%" PRIu32 "x)\n",
                   p->mcp.reconfigs);
            p->panel_ok               = true;
            p->mic_led_error_reported = false;
        } else if ((r == MCP23017_CHECK_FAILED) && p->panel_ok) {
            printf("[B5 PANEEL] MCP23017 reageert niet meer\n");
            p->panel_ok = false;
        }
    }

    ExpanderPortBits raw = { 0U };
    const int64_t t0 = esp_timer_get_time();
    const Mcp23017Error rerr = Mcp23017_read_port(&p->mcp, &raw);
    const uint32_t dt = (uint32_t)(esp_timer_get_time() - t0);
    p->i2c_sum_us += dt;
    p->i2c_max_us  = (dt > p->i2c_max_us) ? dt : p->i2c_max_us;
    ++p->i2c_reads;

    if (rerr != MCP23017_OK) {
        const PanelButtonEvents ev = PanelInput_feed_lost(&p->input);
        *out_lost = true;
        if (ev.released.bits != 0U) {
            ++p->lost_events;
            printf("[B5 PANEEL] onleesbaar (%s): ALLE ingedrukte knoppen losgelaten (fail-safe)\n",
                   Mcp23017Error_name(rerr));
        }
        return ev;
    }
    return PanelInput_feed(&p->input, raw);
}

void BringupB5_poll(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    B5Panel_Owned *p = &ctx->rt->panel;
    bool lost = false;
    const PanelButtonEvents ev = BringupB5_sample(ctx, &lost);
    if (p->live_test && ((ev.pressed.bits | ev.released.bits) != 0U)) {
        print_events(ctx, ev);
        show_live(ctx, ev.held);
    }
}

void BringupB5_show(BringupTaskContext_Owned *ctx, PanelLedStatus status, bool mic_on) {
    assert(ctx != NULL);
    if (!ctx->rt->panel.is_initialized) {
        return;
    }
    show_status(ctx, status, ctx->board->led_brightness);
    set_mic_led(ctx, mic_on);
}

void BringupB5_dark(BringupTaskContext_Owned *ctx) {
    BringupB5_show(ctx, (PanelLedStatus){0}, false);
}

void BringupB5_status(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    B5Panel_Owned *p = &ctx->rt->panel;
    if (!p->is_initialized || !p->mcp.is_initialized) {
        printf("           paneel: niet aangesloten | LEDs: %s (%" PRIu32 " frames, %" PRIu32 " fouten)\n",
               p->strip_ok ? "actief" : "uit", p->strip.frames_sent, p->strip.tx_errors);
        return;
    }
    const uint32_t avg = (p->i2c_reads > 0U) ? (uint32_t)(p->i2c_sum_us / p->i2c_reads) : 0U;
    printf("           paneel: %s | I2C lezen gem %" PRIu32 " us piek %" PRIu32 " us | leesfouten %" PRIu32
           " | herstel %" PRIu32 " | fail-safe %" PRIu32 " | LED-frames %" PRIu32 " (fout %" PRIu32 ")\n",
           p->panel_ok ? "OK" : "FOUT", avg, p->i2c_max_us, p->mcp.read_errors, p->mcp.reconfigs,
           p->lost_events, p->strip.frames_sent, p->strip.tx_errors);
    p->i2c_sum_us = 0U;
    p->i2c_max_us = 0U;
    p->i2c_reads  = 0U;
}

static void toggle_live_test(BringupTaskContext_Owned *ctx) {
    B5Panel_Owned *p = &ctx->rt->panel;
    p->live_test = !p->live_test;
    if (p->live_test) {
        if (!p->panel_ok && (ctx->board->panel_map != NULL)) {
            printf("[B5] Paneel niet actief, opnieuw zoeken...\n");
            init_expander(ctx);
        }
        printf("[B5] PANEELTEST AAN%s: druk knoppen in (elke knop 1x INGEDRUKT en 1x LOS verwacht). [e] = stoppen\n",
               p->panel_ok ? "" : " (ZONDER knoppen: alleen LEDs)");
        show_live(ctx, PanelInput_held(&p->input));
    } else {
        printf("[B5] PANEELTEST UIT (fail-safe loslaten tot nu: %" PRIu32 "x, I2C-leesfouten %" PRIu32
               ", herstelde resets %" PRIu32 ")\n", p->lost_events, p->mcp.read_errors, p->mcp.reconfigs);
        show_dark(ctx);
        set_mic_led(ctx, false);
    }
}

static void led_walk_and_measure(BringupTaskContext_Owned *ctx) {
    B5Panel_Owned *p = &ctx->rt->panel;
    if (!p->strip_ok) {
        printf("[B5] Geen LED-keten actief.\n");
        return;
    }
    const PanelLedLayout *layout = ctx->board->led_layout;
    const CurrentUa budget = p->budget;

    printf("[B5] LED-RONDGANG: elke LED %u ms wit (helderheid %u/255)\n",
           (unsigned)B5_WALK_STEP_MS, (unsigned)ctx->board->led_brightness.level);
    for (uint8_t i = 0U; i < layout->count; ++i) {
        memset(&p->frame, 0, sizeof(p->frame));
        p->frame.count = layout->count;
        const uint8_t v = ctx->board->led_brightness.level;
        p->frame.px[i] = (RgbColor){ .r = v, .g = v, .b = v };
        LedFrame_limit_current(&p->frame, &ctx->board->led_current, budget);
        const PanelLedDef *d = &layout->leds[i];
        printf("  LED %u: %s", (unsigned)i,
               (d->role == PANEL_LED_ROLE_NETWORK) ? "netwerk" :
               (d->role == PANEL_LED_ROLE_PERSON)  ? "persoon" : "reserve");
        if (d->role == PANEL_LED_ROLE_PERSON) {
            printf(" %u", (unsigned)(d->person_channel + 1U));
        }
        printf("\n");
        p->frame_valid = (LedStrip_show(&p->strip, &p->frame) == LED_STRIP_OK);
        vTaskDelay(pdMS_TO_TICKS(B5_WALK_STEP_MS));
    }

    printf("[B5] STROOMMETING op LED 1: meet de 5 V-stroom van de keten met een multimeter.\n");
    printf("     Eerst alles uit (ruststroom van %u LEDs):\n", (unsigned)layout->count);
    show_dark(ctx);
    vTaskDelay(pdMS_TO_TICKS(B5_MEASURE_STEP_MS));
    static const char *const k_names[3] = { "ROOD", "GROEN", "BLAUW" };
    for (uint8_t c = 0U; c < 3U; ++c) {
        memset(&p->frame, 0, sizeof(p->frame));
        p->frame.count = layout->count;
        p->frame.px[1] = (RgbColor){ .r = (c == 0U) ? 255U : 0U, .g = (c == 1U) ? 255U : 0U,
                                     .b = (c == 2U) ? 255U : 0U };
        LedFrame_limit_current(&p->frame, &ctx->board->led_current, budget);
        printf("     LED 1 %s op %u/255 (stroom = deze waarde min de ruststroom)\n", k_names[c],
               (unsigned)((c == 0U) ? p->frame.px[1].r : (c == 1U) ? p->frame.px[1].g : p->frame.px[1].b));
        p->frame_valid = (LedStrip_show(&p->strip, &p->frame) == LED_STRIP_OK);
        vTaskDelay(pdMS_TO_TICKS(B5_MEASURE_STEP_MS));
    }
    show_dark(ctx);
    printf("[B5] Klaar. Zet de gemeten waarden in led_current van het boardprofiel.\n");
}

NODISCARD bool BringupB5_handle_key(BringupTaskContext_Owned *ctx, ConsoleKey key) {
    assert(ctx != NULL);
    if (!ctx->rt->panel.is_initialized) {
        return false;
    }
    switch (key.ch) {
        case 'e': toggle_live_test(ctx);       return true;
        case 'E': led_walk_and_measure(ctx);   return true;
        default:                               return false;
    }
}

static_assert(B5_CHECK_TICKS * BRINGUP_POLL_PERIOD_MS == 1000U, "Supervision every 1 s");
static_assert(sizeof(((B5Panel_Owned *)0)->strip.grb) == UHURA_PANEL_MAX_LEDS * UHURA_WS2812_BYTES_PER_LED,
              "GRB buffer holds the largest frame");
