#include "platform/esp32/bringup_esp32.h"

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "sdkconfig.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* =========================================================================
 * Step B4a — Identity, Local Configuration, Factory Reset & Wi-Fi
 * (docs/DESIGN_ESP32_BRINGUP.md "Stap B4 — Uitgewerkt ontwerp")
 *
 *   [w] Wi-Fi SSID + passphrase (masked)   [n] station name   [k] kring
 *   [a] allow-listen (+CODE / -CODE)       [i] identity & settings
 *   [b] bind a person button to a box code (Besluit 4, B5c)
 *   [S] Wi-Fi scan: which 2.4 GHz networks does the box see? (diagnostics)
 *   [F] factory reset: PIN (Kconfig, default 1234) + confirmation ->
 *       Wi-Fi off, amp silent, RAM secrets wiped, NVS partition PHYSICALLY
 *       erased and verified 0xFF, restart with a brand-new identity.
 *
 * Settings are only ever changed here, locally on the box (Invariant #5), and
 * are only written while the device is quiet (Invariant #3).
 * ========================================================================= */

enum {
    B4_LINE_TIMEOUT_MS    = 60000U,
    B4_PIN_TIMEOUT_MS     = 30000U,
    B4_RESTART_DELAY_MS   = 2000U
};

static const char k_reset_pin[] = CONFIG_UHURA_FACTORY_RESET_PIN;

/* ---- helpers ------------------------------------------------------------ */

NODISCARD static DeviceActivity device_activity(const BringupTaskContext_Owned *ctx) {
    const bool playback_idle = SpscPcmRing_available_slots(&ctx->sram_audio->playback_ring).count == 0U;
    const bool capture_off   = AudioI2s_capture_gate(&ctx->rt->audio_i2s) == CAPTURE_GATE_OFF;
    return (playback_idle && capture_off) ? DEVICE_QUIET : DEVICE_AUDIO_ACTIVE;
}

static void print_ipv4(Ipv4AddrBe ip) {
    /* lwIP stores the address in network byte order: first octet in the low byte */
    printf("%u.%u.%u.%u",
           (unsigned)(ip.addr_be & 0xFFU), (unsigned)((ip.addr_be >> 8U) & 0xFFU),
           (unsigned)((ip.addr_be >> 16U) & 0xFFU), (unsigned)((ip.addr_be >> 24U) & 0xFFU));
}

static void print_heap(const char *label) {
    printf("  - Heap %-10s: intern vrij %u KB (grootste blok %u KB, laagste ooit %u KB) | PSRAM vrij %u KB\n",
           label,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
           (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
           (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U));
}

static void print_wifi_status(const WifiStation_Owned *wifi) {
    const WifiStatus st = WifiStation_status(wifi);
    printf("  - Wi-Fi          : %s", WifiStation_state_name(st.state));
    if (st.state == WIFI_STATE_CONNECTED) {
        printf(" | IP ");
        print_ipv4(st.ip);
        printf(" | RSSI %d dBm", (int)st.rssi.dbm);
    }
    printf(" | verbroken %" PRIu32 "x (laatste reden %u)\n", st.disconnects, (unsigned)st.last_reason);
}

static void print_identity(BringupTaskContext_Owned *ctx) {
    const IdentityNvs_Owned *id  = &ctx->rt->identity;
    const NodeConfig_Owned  *cfg = &id->config;
    const NodeCodeString code = IdentityNvs_node_code(id);
    printf("  - Mijn Code      : %s\n", code.chars);
    printf("  - Postnaam       : %s\n", cfg->name.text);
    printf("  - Kring(en)      :");
    for (uint8_t i = 0U; i < cfg->kring_count; ++i) {
        printf(" \"%s\"", cfg->kringen[i].text);
    }
    printf("\n");
    if (cfg->has_wifi) {
        printf("  - Wi-Fi netwerk  : \"%s\" (wachtwoord: %s)\n", cfg->wifi_ssid.text,
               (cfg->wifi_pass.text[0] == '\0') ? "geen, open netwerk" : "ingesteld, verborgen");
    } else {
        printf("  - Wi-Fi netwerk  : niet ingesteld -> [w]\n");
    }
    printf("  - Mag luisteren  : %u post(en)%s\n", (unsigned)cfg->allow_count,
           (cfg->allow_count == 0U) ? " (niemand: veilige standaard)" : "");
    for (uint8_t i = 0U; i < cfg->allow_count; ++i) {
        printf("      %s\n", CryptoIdentity_format_node_code(cfg->allow_listen[i]).chars);
    }
    printf("  - Knoppen        : %s\n", (cfg->channel_bound_mask == 0U) ? "geen gekoppeld -> [b]" : "");
    for (uint8_t i = 0U; i < NODE_PERSON_CHANNELS_MAX; ++i) {
        NodeId node = {0};
        if (NodeConfig_channel_node(cfg, (PersonChannel){ .index = i }, &node)) {
            printf("      knop %u -> %s\n", (unsigned)(i + 1U), CryptoIdentity_format_node_code(node).chars);
        }
    }
    const NvsUsage u = IdentityNvs_usage();
    printf("  - NVS            : %" PRIu32 " entries gebruikt, %" PRIu32 " vrij, %" PRIu32 " namespaces\n",
           u.used_entries, u.free_entries, u.namespaces);
}

NODISCARD static bool save_config(BringupTaskContext_Owned *ctx) {
    const IdentityNvsError err = IdentityNvs_save_config(&ctx->rt->identity, device_activity(ctx));
    printf("  Opslaan in NVS: %s\n", IdentityNvs_error_text(err));
    return err == IDENTITY_NVS_OK;
}

NODISCARD static ConsoleLineStatus prompt(BringupTaskContext_Owned *ctx, const char *question,
                                          ConsoleLineParams params, ConsoleLine_Owned *out) {
    printf("  %s ", question);
    (void)fflush(stdout);
    return ConsoleUart_read_line(&ctx->rt->console, params, out);
}

/* ---- menu actions ------------------------------------------------------- */

static void menu_wifi(BringupTaskContext_Owned *ctx) {
    NodeConfig_Owned *cfg = &ctx->rt->identity.config;
    ConsoleLine_Owned ssid = {0};
    ConsoleLine_Owned pass = {0};
    printf("\n[w] Wi-Fi instellen (ESC = annuleren)\n");
    if (prompt(ctx, "Netwerknaam (SSID):",
               (ConsoleLineParams){ .echo = CONSOLE_ECHO_PLAIN, .timeout = { .ms = B4_LINE_TIMEOUT_MS } },
               &ssid) != CONSOLE_LINE_OK) {
        return;
    }
    if (prompt(ctx, "Wachtwoord (leeg = open netwerk):",
               (ConsoleLineParams){ .echo = CONSOLE_ECHO_MASKED, .timeout = { .ms = B4_LINE_TIMEOUT_MS } },
               &pass) != CONSOLE_LINE_OK) {
        ConsoleLine_wipe(&ssid);
        return;
    }
    const NodeConfigError err = NodeConfig_set_wifi(cfg, (WifiCredentialsParams){
        .ssid = ConsoleLine_loan(&ssid), .passphrase = ConsoleLine_loan(&pass) });
    ConsoleLine_wipe(&ssid);
    ConsoleLine_wipe(&pass);
    if (err != NODE_CFG_OK) {
        printf("  Ongeldig: %s. Niets gewijzigd.\n", NodeConfig_error_text(err));
        return;
    }
    if (save_config(ctx)) {
        const WifiError werr = WifiStation_connect(&ctx->rt->wifi, cfg);
        printf("  Wi-Fi starten: %s\n", (werr == WIFI_OK) ? "bezig..." : "MISLUKT");
    }
}

static void menu_name(BringupTaskContext_Owned *ctx) {
    ConsoleLine_Owned line = {0};
    printf("\n[n] Postnaam (1..%u tekens, ASCII)\n", (unsigned)NODE_NAME_MAX_CHARS);
    if (prompt(ctx, "Naam:", (ConsoleLineParams){ .echo = CONSOLE_ECHO_PLAIN,
                                                  .timeout = { .ms = B4_LINE_TIMEOUT_MS } },
               &line) != CONSOLE_LINE_OK) {
        return;
    }
    const NodeConfigError err = NodeConfig_set_name(&ctx->rt->identity.config, ConsoleLine_loan(&line));
    if (err != NODE_CFG_OK) {
        printf("  Ongeldig: %s. Niets gewijzigd.\n", NodeConfig_error_text(err));
        return;
    }
    (void)save_config(ctx);
}

static void menu_kring(BringupTaskContext_Owned *ctx) {
    ConsoleLine_Owned line = {0};
    printf("\n[k] Kring (familiegroep). Alle posten die elkaar moeten vinden gebruiken DEZELFDE kring.\n");
    if (prompt(ctx, "Kring:", (ConsoleLineParams){ .echo = CONSOLE_ECHO_PLAIN,
                                                   .timeout = { .ms = B4_LINE_TIMEOUT_MS } },
               &line) != CONSOLE_LINE_OK) {
        return;
    }
    const NodeConfigError err = NodeConfig_set_single_kring(&ctx->rt->identity.config, ConsoleLine_loan(&line));
    if (err != NODE_CFG_OK) {
        printf("  Ongeldig: %s. Niets gewijzigd.\n", NodeConfig_error_text(err));
        return;
    }
    (void)save_config(ctx);
}

static void menu_allow_listen(BringupTaskContext_Owned *ctx) {
    IdentityNvs_Owned *id = &ctx->rt->identity;
    ConsoleLine_Owned line = {0};
    printf("\n[a] Wie mag het 30 s-luistervenster openen? (lokale beslissing, Invariant #5)\n");
    printf("  +XXXX-XXXX-XXXX-XXXX = toestaan, -XXXX-XXXX-XXXX-XXXX = intrekken\n");
    if (prompt(ctx, "Code:", (ConsoleLineParams){ .echo = CONSOLE_ECHO_PLAIN,
                                                  .timeout = { .ms = B4_LINE_TIMEOUT_MS } },
               &line) != CONSOLE_LINE_OK) {
        return;
    }
    if (line.len < 2U || (line.text[0] != '+' && line.text[0] != '-')) {
        printf("  Begin met + of -. Niets gewijzigd.\n");
        return;
    }
    NodeId node = {0};
    const ByteSlice_Loaned code = { .data = (const uint8_t *)&line.text[1], .len = (size_t)line.len - 1U };
    if (CryptoIdentity_parse_node_code(code, &node) != CRYPTO_OK) {
        printf("  Ongeldige code. Niets gewijzigd.\n");
        return;
    }
    if (node.val == id->keypair.node_id.val) {
        printf("  Dat is de eigen code van dit kastje. Niets gewijzigd.\n");
        return;
    }
    const NodeConfigError err = (line.text[0] == '+')
        ? NodeConfig_allow_listen_add(&id->config, node)
        : NodeConfig_allow_listen_remove(&id->config, node);
    if (err != NODE_CFG_OK) {
        printf("  %s. Niets gewijzigd.\n", NodeConfig_error_text(err));
        return;
    }
    printf("  %s %s\n", (line.text[0] == '+') ? "Toegestaan:" : "Ingetrokken:",
           CryptoIdentity_format_node_code(node).chars);
    (void)save_config(ctx);
}

/* [b] Besluit 4: bind a person button to a box code, stored locally in NVS.
 * "3 2250-4DF2-BCA4-B047" = button 3 -> that box, "3 -" = unbind button 3.
 * Only from this menu, i.e. with the intercom stopped (Invariant #3). */
static void menu_bind_button(BringupTaskContext_Owned *ctx) {
    IdentityNvs_Owned *id = &ctx->rt->identity;
    ConsoleLine_Owned line = {0};
    printf("\n[b] Persoonknop koppelen aan een kastje (vast, ook na herstart)\n");
    printf("  'N XXXX-XXXX-XXXX-XXXX' = knop N koppelen, 'N -' = knop N losmaken (N = 1..%u)\n",
           (unsigned)NODE_PERSON_CHANNELS_MAX);
    if (prompt(ctx, "Knop:", (ConsoleLineParams){ .echo = CONSOLE_ECHO_PLAIN,
                                                  .timeout = { .ms = B4_LINE_TIMEOUT_MS } },
               &line) != CONSOLE_LINE_OK) {
        return;
    }
    /* Parse "N" (1 or 2 digits), one space, then "-" or a code */
    uint32_t n   = 0U;
    uint16_t pos = 0U;
    while ((pos < line.len) && (pos < 2U) && (line.text[pos] >= '0') && (line.text[pos] <= '9')) {
        n = (n * 10U) + (uint32_t)(line.text[pos] - '0');
        ++pos;
    }
    if ((pos == 0U) || (n < 1U) || (n > NODE_PERSON_CHANNELS_MAX) || (pos >= line.len) || (line.text[pos] != ' ')) {
        printf("  Formaat: knopnummer, spatie, code of '-'. Niets gewijzigd.\n");
        return;
    }
    ++pos;
    const PersonChannel ch = { .index = (uint8_t)(n - 1U) };
    NodeConfigError err = NODE_CFG_OK;
    if ((((size_t)line.len - (size_t)pos) == 1U) && (line.text[pos] == '-')) {
        err = NodeConfig_unbind_channel(&id->config, ch);
        if (err == NODE_CFG_OK) {
            printf("  Knop %" PRIu32 " losgemaakt.\n", n);
        }
    } else {
        NodeId node = {0};
        const ByteSlice_Loaned code = { .data = (const uint8_t *)&line.text[pos], .len = (size_t)line.len - (size_t)pos };
        if (CryptoIdentity_parse_node_code(code, &node) != CRYPTO_OK) {
            printf("  Ongeldige code. Niets gewijzigd.\n");
            return;
        }
        if (node.val == id->keypair.node_id.val) {
            printf("  Dat is de eigen code van dit kastje. Niets gewijzigd.\n");
            return;
        }
        err = NodeConfig_bind_channel(&id->config, (ChannelBindParams){ .channel = ch, .node = node });
        if (err == NODE_CFG_OK) {
            printf("  Knop %" PRIu32 " -> %s\n", n, CryptoIdentity_format_node_code(node).chars);
        }
    }
    if (err != NODE_CFG_OK) {
        printf("  %s. Niets gewijzigd.\n", NodeConfig_error_text(err));
        return;
    }
    (void)save_config(ctx);
}

/* SSIDs are raw bytes: print printable ASCII and UTF-8, replace control chars */
static void print_ssid_safe(const char *ssid) {
    for (size_t i = 0U; ssid[i] != '\0' && i < (size_t)WIFI_SSID_MAX_CHARS; ++i) {
        const uint8_t c = (uint8_t)ssid[i];
        (void)putchar((c < 0x20U || c == 0x7FU) ? '?' : (int)c);
    }
}

NODISCARD static bool ascii_equal_ignore_case(const char *a, const char *b) {
    size_t i = 0U;
    for (; a[i] != '\0' && b[i] != '\0' && i < (size_t)WIFI_SSID_MAX_CHARS; ++i) {
        char x = a[i];
        char y = b[i];
        x = (x >= 'A' && x <= 'Z') ? (char)(x + ('a' - 'A')) : x;
        y = (y >= 'A' && y <= 'Z') ? (char)(y + ('a' - 'A')) : y;
        if (x != y) {
            return false;
        }
    }
    return a[i] == b[i];
}

static void menu_wifi_scan(BringupTaskContext_Owned *ctx) {
    const NodeConfig_Owned *cfg = &ctx->rt->identity.config;
    WifiScanResult res;
    printf("\n[S] Wi-Fi scan (2,4 GHz, kanaal 1-13; de ESP32 ziet GEEN 5 GHz)...\n");
    (void)fflush(stdout);
    const WifiError err = WifiStation_scan(&ctx->rt->wifi, &res);
    if (err != WIFI_OK) {
        printf("  ! Scan mislukt (fout %d)\n", (int)err);
        return;
    }
    printf("  %u netwerk(en) gevonden%s\n", (unsigned)res.total_found,
           (res.total_found > res.count) ? ", sterkste getoond" : "");
    printf("   nr  RSSI  kan  beveiliging  SSID\n");
    bool exact = false;
    int  near_idx = -1;
    for (uint8_t i = 0U; i < res.count; ++i) {
        const WifiScanEntry *e = &res.entries[i];
        const bool is_cfg = cfg->has_wifi && (strcmp(e->ssid, cfg->wifi_ssid.text) == 0);
        exact = exact || is_cfg;
        if (!is_cfg && cfg->has_wifi && near_idx < 0 &&
            ascii_equal_ignore_case(e->ssid, cfg->wifi_ssid.text)) {
            near_idx = (int)i;
        }
        printf("  %3u  %4d  %3u  %-11s  \"", (unsigned)(i + 1U), (int)e->rssi.dbm,
               (unsigned)e->channel, WifiStation_security_name(e->security));
        print_ssid_safe(e->ssid);
        printf("\"%s%s\n", (e->ssid[0] == '\0') ? " (verborgen)" : "",
               is_cfg ? "  <- INGESTELD" : "");
    }
    if (!cfg->has_wifi) {
        printf("  Nog geen netwerk ingesteld: kies er een met [w].\n");
        return;
    }
    if (exact) {
        const bool connected = WifiStation_status(&ctx->rt->wifi).state == WIFI_STATE_CONNECTED;
        printf("  Ingesteld netwerk \"%s\" is zichtbaar%s\n", cfg->wifi_ssid.text,
               connected ? " en VERBONDEN."
                         : ". Lukt verbinden niet: controleer het wachtwoord (reden 202/204/15).");
        return;
    }
    if (WifiStation_status(&ctx->rt->wifi).state == WIFI_STATE_CONNECTED) {
        printf("  ! Verbonden met \"%s\", maar deze scan zag het netwerk niet: het signaal is\n"
               "    marginaal (zwakke RSSI of geen antenne). Reken op pakketverlies.\n",
               cfg->wifi_ssid.text);
        return;
    }
    printf("  ! Ingesteld netwerk \"%s\" is NIET zichtbaar op 2,4 GHz (verklaart reden 201).\n",
           cfg->wifi_ssid.text);
    if (near_idx >= 0) {
        printf("    Bedoel je \"%s\"? Hoofdletters tellen mee: stel opnieuw in met [w].\n",
               res.entries[near_idx].ssid);
    }
    printf("    Mogelijke oorzaken: netwerk zendt alleen op 5 GHz (hotspot: iPhone 'Maximaliseer\n");
    printf("    compatibiliteit' aan / Android band 2,4 GHz), verborgen SSID, of te ver weg.\n");
}

/* Wipes RAM that may hold secrets or private audio outside the identity module */
static void wipe_other_ram_secrets(BringupTaskContext_Owned *ctx) {
    IntercomCore_wipe(&ctx->psram_app->primary_core);
    IntercomCore_wipe(&ctx->psram_app->loopback_peer_core);
    SwitchboardClient_wipe(&ctx->psram_app->sb_client);
    /* Recorded speech from the B3 loopback is private too */
    memset(ctx->psram_capture->recorder.frames, 0, sizeof(ctx->psram_capture->recorder.frames));
    LoopbackRecorder_init(&ctx->psram_capture->recorder);
}

static void menu_factory_reset(BringupTaskContext_Owned *ctx) {
    ConsoleLine_Owned pin = {0};
    ConsoleLine_Owned yes = {0};
    printf("\n[F] FABRIEKSRESET: wist ALLE sleutels, kringen, Wi-Fi en luisterrechten.\n");
    printf("    Bedoeld voor verhuizen naar een nieuwe bewoner (AGENTS.md Invariant #7).\n");
    if (prompt(ctx, "Pincode:", (ConsoleLineParams){ .echo = CONSOLE_ECHO_MASKED,
                                                     .timeout = { .ms = B4_PIN_TIMEOUT_MS } },
               &pin) != CONSOLE_LINE_OK) {
        printf("  Niets gewist.\n");
        return;
    }
    const bool pin_ok = (pin.len == strlen(k_reset_pin)) && (memcmp(pin.text, k_reset_pin, pin.len) == 0);
    ConsoleLine_wipe(&pin);
    if (!pin_ok) {
        printf("  Onjuiste pincode. Niets gewist.\n");
        return;
    }
    if (prompt(ctx, "Alle sleutels en instellingen wissen? [j/N]:",
               (ConsoleLineParams){ .echo = CONSOLE_ECHO_PLAIN, .timeout = { .ms = B4_PIN_TIMEOUT_MS } },
               &yes) != CONSOLE_LINE_OK ||
        !((yes.len == 1U && (yes.text[0] == 'j' || yes.text[0] == 'J')) ||
          (yes.len == 2U && (yes.text[0] == 'j' || yes.text[0] == 'J') &&
                            (yes.text[1] == 'a' || yes.text[1] == 'A')))) {
        printf("  Niet bevestigd. Niets gewist.\n");
        return;
    }

    const NodeCodeString old_code = IdentityNvs_node_code(&ctx->rt->identity);
    printf("  1/5 Wi-Fi stoppen (geen bakens meer)...\n");
    WifiStation_stop(&ctx->rt->wifi);
    printf("  2/5 Versterker stil (Hi-Z -> PDN# LAAG)...\n");
    Tas5805mAmp_shutdown(&ctx->rt->amp);
    printf("  3/5 Geheimen in RAM wissen (sleutels, sessies, opnames)...\n");
    wipe_other_ram_secrets(ctx);
    printf("  4/5 NVS-partitie fysiek wissen + elke byte controleren...\n");
    (void)fflush(stdout);
    const IdentityNvsError err = IdentityNvs_factory_wipe(&ctx->rt->identity);
    if (err != IDENTITY_NVS_OK) {
        printf("\n  !!! FABRIEKSRESET NIET VOLLEDIG: %s !!!\n", IdentityNvs_error_text(err));
        printf("  !!! Kastje NIET meegeven. Herflash met 'esptool erase_flash' en meld dit. !!!\n");
        return; /* No restart: the operator must see this */
    }
    printf("  5/5 Gecontroleerd: partitie volledig leeg (alle bytes 0xFF).\n");
    printf("  Oude code %s bestaat niet meer. Herstart met NIEUWE identiteit...\n", old_code.chars);
    (void)fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(B4_RESTART_DELAY_MS));
    esp_restart();
}

/* ---- public ------------------------------------------------------------- */

void BringupB4_print_menu(void) {
    printf("=== STAP B4a (identiteit & netwerk) ========================================\n");
    printf("  [w] Wi-Fi   [S] Wi-Fi scan   [n] naam   [k] kring   [a] luisterrecht   [b] knop koppelen   [i] info\n");
    printf("  [F] FABRIEKSRESET (pincode) - alles wissen bij verhuizen\n");
    printf("  [T] live intercom starten (B4b)\n");
    printf("============================================================================\n");
}

void BringupB4_init(BringupTaskContext_Owned *ctx, B4Network_Owned *b4) {
    assert(ctx != NULL);
    assert(b4 != NULL);
    printf("========================================================================\n");
    printf("  UHURA INTERCOM - ESP32 BRING-UP STAP B4a (IDENTITEIT & WI-FI)\n");
    printf("========================================================================\n");

    if (!ctx->rt->identity.is_initialized) {
        printf("  ! Identiteit niet geladen (zie boot-log). B4a niet beschikbaar.\n");
        return;
    }
    printf("\n[B4.1] Identiteit & instellingen (NVS)%s:\n",
           ctx->rt->identity.created_new_identity ? " - NIEUW AANGEMAAKT deze boot" : "");
    print_identity(ctx);

    printf("\n[B4.2] Wi-Fi station:\n");
    print_heap("voor Wi-Fi");
    const WifiError ierr = WifiStation_init(&ctx->rt->wifi);
    if (ierr != WIFI_OK) {
        printf("  ! Wi-Fi init fout %d\n", (int)ierr);
    } else if (ctx->rt->identity.config.has_wifi) {
        const WifiError cerr = WifiStation_connect(&ctx->rt->wifi, &ctx->rt->identity.config);
        printf("  - Verbinden met \"%s\": %s\n", ctx->rt->identity.config.wifi_ssid.text,
               (cerr == WIFI_OK) ? "bezig..." : "MISLUKT");
    } else {
        printf("  - Geen Wi-Fi ingesteld: gebruik [w].\n");
    }
    print_heap("na Wi-Fi");

    b4->last_state       = WIFI_STATE_OFF;
    b4->last_disconnects = 0U;
    b4->is_initialized   = true;
}

void BringupB4_poll(BringupTaskContext_Owned *ctx, B4Network_Owned *b4) {
    assert(ctx != NULL);
    assert(b4 != NULL);
    WifiStation_poll(&ctx->rt->wifi);
    const WifiStatus st = WifiStation_status(&ctx->rt->wifi);
    if (st.state != b4->last_state) {
        printf("[B4 Wi-Fi] %s -> %s\n", WifiStation_state_name(b4->last_state),
               WifiStation_state_name(st.state));
        if (st.state == WIFI_STATE_CONNECTED) {
            print_wifi_status(&ctx->rt->wifi);
            print_heap("verbonden");
        }
        b4->last_state = st.state;
    }
}

NODISCARD bool BringupB4_handle_key(BringupTaskContext_Owned *ctx, B4Network_Owned *b4,
                                    ConsoleKey key) {
    assert(ctx != NULL);
    assert(b4 != NULL);
    switch (key.ch) {
        case 'w': case 'W': menu_wifi(ctx);          return true;
        case 'n': case 'N': menu_name(ctx);          return true;
        case 'k': case 'K': menu_kring(ctx);         return true;
        case 'a': case 'A': menu_allow_listen(ctx);  return true;
        case 'b': case 'B': menu_bind_button(ctx);   return true;
        case 'i': case 'I':
            printf("\n[i] Identiteit & netwerk\n");
            print_identity(ctx);
            print_wifi_status(&ctx->rt->wifi);
            print_heap("nu");
            return true;
        case 'F':           menu_factory_reset(ctx); return true; /* Capital F only */
        case 'S':           menu_wifi_scan(ctx);     return true; /* Capital S: [s] = B3 source */
        default:            return false;
    }
}
