#include "core/node_config.h"
#include "core/panel_leds.h"

#include "monocypher.h"

#include <string.h>

static const char k_default_kring[] = "thuis";

static_assert(sizeof(k_default_kring) - 1U <= NODE_KRING_MAX_CHARS, "Default kring must fit");

NODISCARD static bool is_printable_ascii(uint8_t c) {
    return (c >= 0x20U) && (c <= 0x7EU);
}

/* Validates 1..max printable ASCII bytes (empty allowed only if min_len == 0) */
NODISCARD static NodeConfigError check_text(ByteSlice_Loaned text, size_t min_len, size_t max_len) {
    if (text.len == 0U) {
        return (min_len == 0U) ? NODE_CFG_OK : NODE_CFG_ERR_EMPTY;
    }
    assert(text.data != NULL);
    if (text.len > max_len) {
        return NODE_CFG_ERR_TOO_LONG;
    }
    if (text.len < min_len) {
        return NODE_CFG_ERR_TOO_SHORT;
    }
    for (size_t i = 0U; i < text.len; ++i) {
        if (!is_printable_ascii(text.data[i])) {
            return NODE_CFG_ERR_BAD_CHAR;
        }
    }
    return NODE_CFG_OK;
}

static void copy_text(char *dst, size_t cap, ByteSlice_Loaned src) {
    assert(src.len < cap);
    memset(dst, 0, cap);
    if (src.len > 0U) {
        memcpy(dst, src.data, src.len);
    }
}

NODISCARD static bool kring_equals(const KringName *k, ByteSlice_Loaned text) {
    return (strlen(k->text) == text.len) && (memcmp(k->text, text.data, text.len) == 0);
}

void NodeConfig_init_defaults(NodeConfig_Owned *cfg, ByteSlice_Loaned default_name) {
    assert(cfg != NULL);
    memset(cfg, 0, sizeof(*cfg));
    const NodeConfigError err = NodeConfig_set_name(cfg, default_name);
    assert(err == NODE_CFG_OK);
    (void)err;
    copy_text(cfg->kringen[0].text, sizeof(cfg->kringen[0].text),
              (ByteSlice_Loaned){ .data = (const uint8_t *)k_default_kring,
                                  .len  = sizeof(k_default_kring) - 1U });
    cfg->kring_count    = 1U;
    cfg->is_initialized = true;
}

NODISCARD NodeConfigError NodeConfig_set_name(NodeConfig_Owned *cfg, ByteSlice_Loaned name) {
    assert(cfg != NULL);
    const NodeConfigError err = check_text(name, 1U, NODE_NAME_MAX_CHARS);
    if (err == NODE_CFG_OK) {
        copy_text(cfg->name.text, sizeof(cfg->name.text), name);
    }
    return err;
}

NODISCARD NodeConfigError NodeConfig_set_single_kring(NodeConfig_Owned *cfg, ByteSlice_Loaned kring) {
    assert(cfg != NULL);
    const NodeConfigError err = check_text(kring, 1U, NODE_KRING_MAX_CHARS);
    if (err != NODE_CFG_OK) {
        return err;
    }
    memset(cfg->kringen, 0, sizeof(cfg->kringen));
    copy_text(cfg->kringen[0].text, sizeof(cfg->kringen[0].text), kring);
    cfg->kring_count = 1U;
    return NODE_CFG_OK;
}

NODISCARD NodeConfigError NodeConfig_add_kring(NodeConfig_Owned *cfg, ByteSlice_Loaned kring) {
    assert(cfg != NULL);
    assert(cfg->kring_count <= UHURA_MAX_KRINGEN);
    const NodeConfigError err = check_text(kring, 1U, NODE_KRING_MAX_CHARS);
    if (err != NODE_CFG_OK) {
        return err;
    }
    for (uint8_t i = 0U; i < cfg->kring_count; ++i) {
        if (kring_equals(&cfg->kringen[i], kring)) {
            return NODE_CFG_ERR_DUPLICATE;
        }
    }
    if (cfg->kring_count >= UHURA_MAX_KRINGEN) {
        return NODE_CFG_ERR_FULL;
    }
    copy_text(cfg->kringen[cfg->kring_count].text, sizeof(cfg->kringen[0].text), kring);
    cfg->kring_count = (uint8_t)(cfg->kring_count + 1U);
    return NODE_CFG_OK;
}

NODISCARD NodeConfigError NodeConfig_set_wifi(NodeConfig_Owned *cfg, WifiCredentialsParams creds) {
    assert(cfg != NULL);
    /* SSID: 1..32 bytes; we accept printable ASCII only (no hidden control chars) */
    NodeConfigError err = check_text(creds.ssid, 1U, WIFI_SSID_MAX_CHARS);
    if (err != NODE_CFG_OK) {
        return err;
    }
    if (creds.passphrase.len > 0U) {
        err = check_text(creds.passphrase, WIFI_PASS_MIN_CHARS, WIFI_PASS_MAX_CHARS);
        if (err != NODE_CFG_OK) {
            return err;
        }
    }
    copy_text(cfg->wifi_ssid.text, sizeof(cfg->wifi_ssid.text), creds.ssid);
    copy_text(cfg->wifi_pass.text, sizeof(cfg->wifi_pass.text), creds.passphrase);
    cfg->has_wifi = true;
    return NODE_CFG_OK;
}

NODISCARD bool NodeConfig_allows_listen(const NodeConfig_Owned *cfg, NodeId node) {
    assert(cfg != NULL);
    for (uint8_t i = 0U; i < cfg->allow_count; ++i) {
        if (cfg->allow_listen[i].val == node.val) {
            return true;
        }
    }
    return false;
}

NODISCARD NodeConfigError NodeConfig_allow_listen_add(NodeConfig_Owned *cfg, NodeId node) {
    assert(cfg != NULL);
    assert(cfg->allow_count <= NODE_ALLOW_LISTEN_MAX);
    if (NodeConfig_allows_listen(cfg, node)) {
        return NODE_CFG_ERR_DUPLICATE;
    }
    if (cfg->allow_count >= NODE_ALLOW_LISTEN_MAX) {
        return NODE_CFG_ERR_FULL;
    }
    cfg->allow_listen[cfg->allow_count] = node;
    cfg->allow_count = (uint8_t)(cfg->allow_count + 1U);
    return NODE_CFG_OK;
}

NODISCARD NodeConfigError NodeConfig_allow_listen_remove(NodeConfig_Owned *cfg, NodeId node) {
    assert(cfg != NULL);
    for (uint8_t i = 0U; i < cfg->allow_count; ++i) {
        if (cfg->allow_listen[i].val == node.val) {
            /* Keep order: shift the tail down by one */
            for (uint8_t j = i; (uint8_t)(j + 1U) < cfg->allow_count; ++j) {
                cfg->allow_listen[j] = cfg->allow_listen[j + 1U];
            }
            cfg->allow_count = (uint8_t)(cfg->allow_count - 1U);
            cfg->allow_listen[cfg->allow_count] = (NodeId){0};
            return NODE_CFG_OK;
        }
    }
    return NODE_CFG_ERR_NOT_FOUND;
}

void NodeConfig_wipe(NodeConfig_Owned *cfg) {
    assert(cfg != NULL);
    crypto_wipe(cfg, sizeof(*cfg)); /* Monocypher: guaranteed not optimised away */
}

NODISCARD const char *NodeConfig_error_text(NodeConfigError err) {
    switch (err) {
        case NODE_CFG_OK:            return "OK";
        case NODE_CFG_ERR_EMPTY:     return "leeg";
        case NODE_CFG_ERR_TOO_LONG:  return "te lang";
        case NODE_CFG_ERR_TOO_SHORT: return "te kort";
        case NODE_CFG_ERR_BAD_CHAR:  return "ongeldig teken (alleen ASCII 0x20..0x7E)";
        case NODE_CFG_ERR_DUPLICATE: return "bestaat al";
        case NODE_CFG_ERR_FULL:      return "lijst vol";
        case NODE_CFG_ERR_NOT_FOUND: return "niet gevonden";
        case NODE_CFG_ERR_BAD_CHANNEL: return "ongeldig knopnummer";
        default:                     return "?";
    }
}

static_assert((uint32_t)NODE_PERSON_CHANNELS_MAX == (uint32_t)UHURA_PANEL_MAX_CHANNELS,
              "One binding slot per possible panel person channel");
static_assert(NODE_PERSON_CHANNELS_MAX <= 16U, "channel_bound_mask holds 16 bits");

NODISCARD NodeConfigError NodeConfig_bind_channel(NodeConfig_Owned *cfg, ChannelBindParams params) {
    assert(cfg != NULL);
    if (params.channel.index >= NODE_PERSON_CHANNELS_MAX) {
        return NODE_CFG_ERR_BAD_CHANNEL;
    }
    for (uint8_t i = 0U; i < NODE_PERSON_CHANNELS_MAX; ++i) {
        const bool bound = (cfg->channel_bound_mask & (1U << i)) != 0U;
        if (bound && (i != params.channel.index) && (cfg->channel_node[i].val == params.node.val)) {
            return NODE_CFG_ERR_DUPLICATE; /* Same person on two buttons: confusing for the resident */
        }
    }
    cfg->channel_node[params.channel.index] = params.node;
    cfg->channel_bound_mask = (uint16_t)(cfg->channel_bound_mask | (1U << params.channel.index));
    return NODE_CFG_OK;
}

NODISCARD NodeConfigError NodeConfig_unbind_channel(NodeConfig_Owned *cfg, PersonChannel channel) {
    assert(cfg != NULL);
    if (channel.index >= NODE_PERSON_CHANNELS_MAX) {
        return NODE_CFG_ERR_BAD_CHANNEL;
    }
    if ((cfg->channel_bound_mask & (1U << channel.index)) == 0U) {
        return NODE_CFG_ERR_NOT_FOUND;
    }
    cfg->channel_node[channel.index] = (NodeId){0};
    cfg->channel_bound_mask = (uint16_t)(cfg->channel_bound_mask & (uint16_t)~(1U << channel.index));
    return NODE_CFG_OK;
}

NODISCARD bool NodeConfig_channel_node(const NodeConfig_Owned *cfg, PersonChannel channel, NodeId *out) {
    assert(cfg != NULL);
    assert(out != NULL);
    *out = (NodeId){0};
    if ((channel.index >= NODE_PERSON_CHANNELS_MAX) || ((cfg->channel_bound_mask & (1U << channel.index)) == 0U)) {
        return false;
    }
    *out = cfg->channel_node[channel.index];
    return true;
}
