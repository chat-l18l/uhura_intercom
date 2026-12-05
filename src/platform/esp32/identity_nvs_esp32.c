#include "platform/esp32/identity_nvs_esp32.h"

#include "bootloader_random.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

enum {
    WIPE_VERIFY_CHUNK_BYTES = 256U,
    KRING_KEY_CHARS         = 8U   /* "kring0".."kring3" + NUL */
};

static const char k_namespace[]  = "uhura";
static const char k_part_label[] = "nvs";

static_assert(sizeof(NodeId) == 8U, "allow-listen blob stores 8-byte NodeIds");

/* ---- helpers ------------------------------------------------------------ */

NODISCARD static ByteSlice_Loaned cstr_slice(const char *s) {
    return (ByteSlice_Loaned){ .data = (const uint8_t *)s, .len = strlen(s) };
}

static void kring_key(uint8_t index, char out[KRING_KEY_CHARS]) {
    assert(index < UHURA_MAX_KRINGEN);
    (void)snprintf(out, KRING_KEY_CHARS, "kring%u", (unsigned)index);
}

/* Reads an optional string key into a NodeConfig setter; missing key = keep default */
NODISCARD static esp_err_t read_str(nvs_handle_t h, const char *key, char *buf, size_t cap) {
    size_t len = cap;
    return nvs_get_str(h, key, buf, &len);
}

static void default_name_from_node(const NodeKeypair_Owned *kp, char out[NODE_NAME_MAX_CHARS + 1U]) {
    const NodeCodeString code = CryptoIdentity_format_node_code(kp->node_id);
    /* "Uhura-" + first code group, e.g. "Uhura-7KQ2" */
    (void)snprintf(out, NODE_NAME_MAX_CHARS + 1U, "Uhura-%.4s", code.chars);
}

static void load_config(nvs_handle_t h, IdentityNvs_Owned *ctx) {
    char name_default[NODE_NAME_MAX_CHARS + 1U];
    default_name_from_node(&ctx->keypair, name_default);
    NodeConfig_init_defaults(&ctx->config, cstr_slice(name_default));

    char buf[WIFI_PASS_MAX_CHARS + 1U];
    if (read_str(h, "name", buf, sizeof(buf)) == ESP_OK) {
        (void)NodeConfig_set_name(&ctx->config, cstr_slice(buf));
    }

    uint8_t kring_n = 0U;
    if (nvs_get_u8(h, "kring_n", &kring_n) == ESP_OK && kring_n > 0U && kring_n <= UHURA_MAX_KRINGEN) {
        for (uint8_t i = 0U; i < kring_n; ++i) {
            char key[KRING_KEY_CHARS];
            kring_key(i, key);
            if (read_str(h, key, buf, sizeof(buf)) != ESP_OK) {
                continue;
            }
            (void)((i == 0U) ? NodeConfig_set_single_kring(&ctx->config, cstr_slice(buf))
                             : NodeConfig_add_kring(&ctx->config, cstr_slice(buf)));
        }
    }

    char ssid[WIFI_SSID_MAX_CHARS + 1U];
    if (read_str(h, "wifi_ssid", ssid, sizeof(ssid)) == ESP_OK) {
        if (read_str(h, "wifi_pass", buf, sizeof(buf)) != ESP_OK) {
            buf[0] = '\0';
        }
        (void)NodeConfig_set_wifi(&ctx->config, (WifiCredentialsParams){
            .ssid = cstr_slice(ssid), .passphrase = cstr_slice(buf) });
    }
    memset(buf, 0, sizeof(buf)); /* May have held the passphrase */

    NodeId allow[NODE_ALLOW_LISTEN_MAX];
    size_t allow_len = sizeof(allow);
    if (nvs_get_blob(h, "allow", allow, &allow_len) == ESP_OK && (allow_len % sizeof(NodeId)) == 0U) {
        for (size_t i = 0U; i < allow_len / sizeof(NodeId); ++i) {
            (void)NodeConfig_allow_listen_add(&ctx->config, allow[i]);
        }
    }

    /* B5c button bindings (absent on older boxes = every button unbound) */
    uint16_t btn_mask = 0U;
    NodeId   btn_nodes[NODE_PERSON_CHANNELS_MAX];
    size_t   btn_len = sizeof(btn_nodes);
    if ((nvs_get_u16(h, "btn_mask", &btn_mask) == ESP_OK) &&
        (nvs_get_blob(h, "btn_nodes", btn_nodes, &btn_len) == ESP_OK) && (btn_len == sizeof(btn_nodes))) {
        for (uint8_t i = 0U; i < NODE_PERSON_CHANNELS_MAX; ++i) {
            if ((btn_mask & (1U << i)) != 0U) {
                (void)NodeConfig_bind_channel(&ctx->config, (ChannelBindParams){
                    .channel = { .index = i }, .node = btn_nodes[i] });
            }
        }
    }
}

NODISCARD static esp_err_t write_config(nvs_handle_t h, const NodeConfig_Owned *cfg) {
    esp_err_t err = nvs_set_u8(h, "schema", (uint8_t)IDENTITY_NVS_SCHEMA_VERSION);
    if (err == ESP_OK) { err = nvs_set_str(h, "name", cfg->name.text); }
    if (err == ESP_OK) { err = nvs_set_u8(h, "kring_n", cfg->kring_count); }
    for (uint8_t i = 0U; (err == ESP_OK) && (i < cfg->kring_count); ++i) {
        char key[KRING_KEY_CHARS];
        kring_key(i, key);
        err = nvs_set_str(h, key, cfg->kringen[i].text);
    }
    for (uint8_t i = cfg->kring_count; (err == ESP_OK) && (i < UHURA_MAX_KRINGEN); ++i) {
        char key[KRING_KEY_CHARS];
        kring_key(i, key);
        const esp_err_t e = nvs_erase_key(h, key);
        err = (e == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : e;
    }
    if (err == ESP_OK && cfg->has_wifi) {
        err = nvs_set_str(h, "wifi_ssid", cfg->wifi_ssid.text);
        if (err == ESP_OK) { err = nvs_set_str(h, "wifi_pass", cfg->wifi_pass.text); }
    }
    if (err == ESP_OK) {
        if (cfg->allow_count > 0U) {
            err = nvs_set_blob(h, "allow", cfg->allow_listen, cfg->allow_count * sizeof(NodeId));
        } else {
            const esp_err_t e = nvs_erase_key(h, "allow");
            err = (e == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : e;
        }
    }
    if (err == ESP_OK) {
        if (cfg->channel_bound_mask != 0U) {
            err = nvs_set_u16(h, "btn_mask", cfg->channel_bound_mask);
            if (err == ESP_OK) {
                err = nvs_set_blob(h, "btn_nodes", cfg->channel_node, sizeof(cfg->channel_node));
            }
        } else {
            esp_err_t e = nvs_erase_key(h, "btn_mask");
            err = (e == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : e;
            if (err == ESP_OK) {
                e   = nvs_erase_key(h, "btn_nodes");
                err = (e == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : e;
            }
        }
    }
    if (err == ESP_OK) { err = nvs_commit(h); }
    return err;
}

/* ---- public ------------------------------------------------------------- */

NODISCARD IdentityNvsError IdentityNvs_boot(IdentityNvs_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Unreadable/foreign layout: start clean (same effect as a factory reset) */
        if (nvs_flash_erase() != ESP_OK) {
            return IDENTITY_NVS_ERR_INIT;
        }
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return IDENTITY_NVS_ERR_INIT;
    }

    nvs_handle_t h = 0U;
    if (nvs_open(k_namespace, NVS_READWRITE, &h) != ESP_OK) {
        return IDENTITY_NVS_ERR_OPEN;
    }

    EntropySeed32 seed = {0};
    size_t seed_len = sizeof(seed.bytes);
    err = nvs_get_blob(h, "seed", seed.bytes, &seed_len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* TRUE randomness without RF: SAR-ADC entropy source. Allowed here only
         * because ADC (PowerSense), I2S and Wi-Fi are not started yet. */
        bootloader_random_enable();
        esp_fill_random(seed.bytes, sizeof(seed.bytes));
        bootloader_random_disable();
        ctx->created_new_identity = true;
        err = nvs_set_blob(h, "seed", seed.bytes, sizeof(seed.bytes));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        if (err != ESP_OK) {
            EntropySeed32_wipe(&seed);
            nvs_close(h);
            return IDENTITY_NVS_ERR_WRITE;
        }
    } else if (err != ESP_OK || seed_len != sizeof(seed.bytes)) {
        EntropySeed32_wipe(&seed);
        nvs_close(h);
        return IDENTITY_NVS_ERR_READ;
    }

    ctx->keypair = CryptoIdentity_keypair_from_seed(seed);
    EntropySeed32_wipe(&seed);
    if (!ctx->keypair.is_valid) {
        nvs_close(h);
        return IDENTITY_NVS_ERR_KEY_INVALID;
    }

    load_config(h, ctx);
    IdentityNvsError result = IDENTITY_NVS_OK;
    if (ctx->created_new_identity && write_config(h, &ctx->config) != ESP_OK) {
        result = IDENTITY_NVS_ERR_WRITE; /* Defaults stay usable in RAM */
    }
    nvs_close(h);
    ctx->is_initialized = true;
    return result;
}

NODISCARD IdentityNvsError IdentityNvs_save_config(IdentityNvs_Owned *ctx, DeviceActivity activity) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (activity != DEVICE_QUIET) {
        return IDENTITY_NVS_ERR_DEVICE_BUSY;
    }
    nvs_handle_t h = 0U;
    if (nvs_open(k_namespace, NVS_READWRITE, &h) != ESP_OK) {
        return IDENTITY_NVS_ERR_OPEN;
    }
    const esp_err_t err = write_config(h, &ctx->config);
    nvs_close(h);
    return (err == ESP_OK) ? IDENTITY_NVS_OK : IDENTITY_NVS_ERR_WRITE;
}

NODISCARD NodeCodeString IdentityNvs_node_code(const IdentityNvs_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    return CryptoIdentity_format_node_code(ctx->keypair.node_id);
}

NODISCARD NvsUsage IdentityNvs_usage(void) {
    nvs_stats_t st = {0};
    if (nvs_get_stats(k_part_label, &st) != ESP_OK) {
        return (NvsUsage){0};
    }
    return (NvsUsage){
        .used_entries = (uint32_t)st.used_entries,
        .free_entries = (uint32_t)st.free_entries,
        .namespaces   = (uint32_t)st.namespace_count
    };
}

NODISCARD IdentityNvsError IdentityNvs_factory_wipe(IdentityNvs_Owned *ctx) {
    assert(ctx != NULL);

    /* 1. RAM secrets first: RAM/PSRAM survive a soft restart */
    NodeKeypair_wipe(&ctx->keypair);
    NodeConfig_wipe(&ctx->config);
    ctx->is_initialized = false;

    /* 2. Physically erase every sector of the NVS partition (de-inits NVS first) */
    if (nvs_flash_erase_partition(k_part_label) != ESP_OK) {
        return IDENTITY_NVS_ERR_ERASE;
    }

    /* 3. Verify: every byte must read back as erased flash (0xFF). NVS is NOT
     *    re-initialised here, because that would write fresh page headers. */
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, k_part_label);
    if (part == NULL) {
        return IDENTITY_NVS_ERR_WIPE_VERIFY;
    }
    uint8_t chunk[WIPE_VERIFY_CHUNK_BYTES];
    for (size_t off = 0U; off < part->size; off += sizeof(chunk)) {
        const size_t n = ((part->size - off) < sizeof(chunk)) ? (part->size - off) : sizeof(chunk);
        if (esp_partition_read(part, off, chunk, n) != ESP_OK) {
            return IDENTITY_NVS_ERR_WIPE_VERIFY;
        }
        for (size_t i = 0U; i < n; ++i) {
            if (chunk[i] != 0xFFU) {
                return IDENTITY_NVS_ERR_WIPE_VERIFY;
            }
        }
    }
    return IDENTITY_NVS_OK;
}

NODISCARD const char *IdentityNvs_error_text(IdentityNvsError err) {
    switch (err) {
        case IDENTITY_NVS_OK:               return "OK";
        case IDENTITY_NVS_ERR_INIT:         return "NVS init mislukt";
        case IDENTITY_NVS_ERR_OPEN:         return "namespace openen mislukt";
        case IDENTITY_NVS_ERR_READ:         return "lezen mislukt";
        case IDENTITY_NVS_ERR_WRITE:        return "schrijven mislukt";
        case IDENTITY_NVS_ERR_KEY_INVALID:  return "sleutel ongeldig";
        case IDENTITY_NVS_ERR_DEVICE_BUSY:  return "audio actief: opslaan geweigerd";
        case IDENTITY_NVS_ERR_ERASE:        return "wissen mislukt";
        case IDENTITY_NVS_ERR_WIPE_VERIFY:  return "VERIFICATIE MISLUKT: partitie niet leeg";
        default:                            return "?";
    }
}

NODISCARD IdentityNvsError IdentityNvs_write_probe(uint32_t rounds, uint32_t *out_max_us) {
    assert(out_max_us != NULL);
    assert(rounds > 0U && rounds <= 64U);
    *out_max_us = 0U;
    nvs_handle_t h = 0U;
    if (nvs_open(k_namespace, NVS_READWRITE, &h) != ESP_OK) {
        return IDENTITY_NVS_ERR_OPEN;
    }
    IdentityNvsError result = IDENTITY_NVS_OK;
    uint8_t blob[64];
    for (uint32_t r = 0U; r < rounds; ++r) {
        memset(blob, (int)(r & 0xFFU), sizeof(blob)); /* New value each round: real flash write */
        const int64_t t0 = esp_timer_get_time();
        esp_err_t err = nvs_set_blob(h, "diag_probe", blob, sizeof(blob));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        const uint32_t dt = (uint32_t)(esp_timer_get_time() - t0);
        *out_max_us = (dt > *out_max_us) ? dt : *out_max_us;
        if (err != ESP_OK) {
            result = IDENTITY_NVS_ERR_WRITE;
            break;
        }
    }
    (void)nvs_erase_key(h, "diag_probe");
    (void)nvs_commit(h);
    nvs_close(h);
    return result;
}
