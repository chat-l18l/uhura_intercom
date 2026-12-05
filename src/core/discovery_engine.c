#include "core/discovery_engine.h"

#include <string.h>

NODISCARD static BeaconError seal(DiscoveryLocalInfo local, const KringKey_Owned *key,
                                  RandomNonce24 nonce, LanBeaconFlags flags,
                                  LanBeaconPacket_Owned *out) {
    return LanBeacon_seal(out, (LanBeaconSealParams){
        .kring_key      = key,
        .nonce          = nonce,
        .flags          = flags,
        .audio_port     = local.local_audio_port,
        .boot_salt      = local.local_boot_salt,
        .sender_node_id = local.local_node_id,
        .sender_pubkey  = local.local_pubkey,
        .station_name   = local.station_name
    });
}

NODISCARD BeaconError DiscoveryEngine_build_beacon(
    DiscoveryLocalInfo     local,
    DiscoveryBeaconParams  params,
    LanBeaconPacket_Owned *out
) {
    assert(out != NULL);
    assert(local.keyring != NULL);
    *out = (LanBeaconPacket_Owned){0};
    if (params.kring_index >= local.keyring->count) {
        return BEACON_ERR_INVALID_PARAMS;
    }
    return seal(local, &local.keyring->keys[params.kring_index], params.nonce,
                (LanBeaconFlags){ .bits = (uint8_t)BEACON_FLAG_NONE }, out);
}

NODISCARD DiscoveryRxStatus DiscoveryEngine_on_datagram(
    IntercomCore_Owned *core,
    DiscoveryLocalInfo  local,
    DiscoveryRxParams   rx,
    DiscoveryRxResult  *out
) {
    assert(core != NULL);
    assert(out != NULL);
    assert(local.keyring != NULL);
    *out = (DiscoveryRxResult){0};

    if (rx.datagram.data == NULL || rx.datagram.len != (size_t)UHURA_LAN_BEACON_BYTES) {
        return DISCOVERY_RX_IGNORED_INVALID;
    }
    LanBeaconInfo opened = {0};
    if (LanBeacon_open_with_keyring(rx.datagram, local.keyring, &opened) != BEACON_OK) {
        return DISCOVERY_RX_IGNORED_INVALID;
    }
    if (opened.sender_node_id.val == local.local_node_id.val) {
        return DISCOVERY_RX_IGNORED_SELF;
    }

    StationId slot = { .id = 0U };
    if (IntercomCore_upsert_discovered_peer(core, (DiscoveredPeerParams){
            .peer_node_id   = opened.sender_node_id,
            .peer_pubkey    = opened.sender_pubkey,
            .peer_boot_salt = opened.boot_salt,
            .station_name   = opened.station_name,
            .now            = rx.now
        }, &slot) != CORE_OK) {
        return DISCOVERY_RX_PEER_REJECTED;
    }

    out->slot           = slot;
    out->peer_node_id   = opened.sender_node_id;
    out->audio_endpoint = (SbUdpEndpoint){ .ip = rx.sender.ip, .port = opened.audio_port };
    memcpy(out->station_name, opened.station_name, sizeof(out->station_name));

    /* Loop-free unicast echo: answer normal beacons only, never a reply */
    const bool is_reply = (opened.flags.bits & (uint8_t)BEACON_FLAG_UNICAST_REPLY) != 0U;
    if (!is_reply && opened.matched_kring_index < local.keyring->count) {
        out->send_reply = seal(local, &local.keyring->keys[opened.matched_kring_index],
                               rx.reply_nonce,
                               (LanBeaconFlags){ .bits = (uint8_t)BEACON_FLAG_UNICAST_REPLY },
                               &out->reply) == BEACON_OK;
    }
    return DISCOVERY_RX_PEER_UPDATED;
}
