#include "core/lan_beacon.h"

#include "monocypher.h"

#include <string.h>

enum {
    BEACON_INNER_MAGIC_0 = 0x55U, /* 'U' */
    BEACON_INNER_MAGIC_1 = 0x48U, /* 'H' */
    BEACON_INNER_MAGIC_2 = 0x4CU, /* 'L' */
    BEACON_INNER_MAGIC_3 = 0x4EU  /* 'N' */
};

static void put_be16(uint8_t *dst, uint16_t v) {
    dst[0] = (uint8_t)((v >> 8U) & 0xFFU);
    dst[1] = (uint8_t)(v & 0xFFU);
}

static void put_be32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)((v >> 24U) & 0xFFU);
    dst[1] = (uint8_t)((v >> 16U) & 0xFFU);
    dst[2] = (uint8_t)((v >> 8U) & 0xFFU);
    dst[3] = (uint8_t)(v & 0xFFU);
}

static void put_be64(uint8_t *dst, uint64_t v) {
    put_be32(&dst[0], (uint32_t)((v >> 32U) & 0xFFFFFFFFULL));
    put_be32(&dst[4], (uint32_t)(v & 0xFFFFFFFFULL));
}

static uint16_t get_be16(const uint8_t *src) {
    return (uint16_t)(((uint16_t)src[0] << 8U) | (uint16_t)src[1]);
}

static uint32_t get_be32(const uint8_t *src) {
    return ((uint32_t)src[0] << 24U) |
           ((uint32_t)src[1] << 16U) |
           ((uint32_t)src[2] << 8U)  |
           (uint32_t)src[3];
}

static uint64_t get_be64(const uint8_t *src) {
    const uint64_t hi = (uint64_t)get_be32(&src[0]);
    const uint64_t lo = (uint64_t)get_be32(&src[4]);
    return (hi << 32U) | lo;
}

NODISCARD ByteSlice_Loaned LanBeaconPacket_loan(const LanBeaconPacket_Owned *self) {
    assert(self != NULL);
    assert(self->is_valid);
    return (ByteSlice_Loaned){
        .data = self->bytes,
        .len  = (size_t)UHURA_LAN_BEACON_BYTES
    };
}

NODISCARD BeaconError LanBeacon_seal(
    LanBeaconPacket_Owned *out_packet,
    LanBeaconSealParams params
) {
    assert(out_packet != NULL);
    *out_packet = (LanBeaconPacket_Owned){0};

    if ((params.kring_key == NULL) ||
        !params.kring_key->is_valid ||
        (params.audio_port.port == 0U) ||
        (params.sender_node_id.val == 0ULL)) {
        return BEACON_ERR_INVALID_PARAMS;
    }

    /* Enforce cryptographic invariant: SenderNodeId MUST match SenderPublicKey */
    const NodeId expected_id = CryptoIdentity_node_id_from_pubkey(params.sender_pubkey);
    if (expected_id.val != params.sender_node_id.val) {
        return BEACON_ERR_SPOOFED_NODE_ID;
    }

    uint8_t plain[UHURA_LAN_BEACON_PLAIN_BYTES];
    memset(plain, 0, sizeof(plain));

    plain[0] = (uint8_t)BEACON_INNER_MAGIC_0;
    plain[1] = (uint8_t)BEACON_INNER_MAGIC_1;
    plain[2] = (uint8_t)BEACON_INNER_MAGIC_2;
    plain[3] = (uint8_t)BEACON_INNER_MAGIC_3;
    plain[4] = (uint8_t)UHURA_LAN_BEACON_VERSION;
    plain[5] = params.flags.bits;
    put_be16(&plain[6], params.audio_port.port);
    put_be32(&plain[8], params.boot_salt.val);
    put_be64(&plain[12], params.sender_node_id.val);
    memcpy(&plain[20], params.sender_pubkey.bytes, (size_t)UHURA_CRYPTO_KEY_BYTES);

    if (params.station_name != NULL) {
        for (size_t i = 0U; i < (size_t)UHURA_LAN_BEACON_NAME_FIELD_LEN; ++i) {
            if (params.station_name[i] == '\0') {
                break;
            }
            plain[52U + i] = (uint8_t)params.station_name[i];
        }
    }

    memcpy(&out_packet->bytes[0], params.nonce.bytes, (size_t)UHURA_LAN_BEACON_NONCE_BYTES);

    uint8_t *cipher_dst = &out_packet->bytes[UHURA_LAN_BEACON_NONCE_BYTES];
    uint8_t *mac_dst    = &out_packet->bytes[UHURA_LAN_BEACON_NONCE_BYTES + UHURA_LAN_BEACON_PLAIN_BYTES];

    crypto_aead_lock(
        cipher_dst,
        mac_dst,
        params.kring_key->key_bytes,
        params.nonce.bytes,
        NULL,
        0U,
        plain,
        sizeof(plain)
    );

    crypto_wipe(plain, sizeof(plain));
    out_packet->is_valid = true;
    return BEACON_OK;
}

NODISCARD BeaconError LanBeacon_open_with_keyring(
    ByteSlice_Loaned raw_datagram,
    const KringKeyring_Owned *keyring,
    LanBeaconInfo *out_info
) {
    assert(keyring != NULL);
    assert(out_info != NULL);
    memset(out_info, 0, sizeof(*out_info));

    if ((raw_datagram.data == NULL) || (raw_datagram.len != (size_t)UHURA_LAN_BEACON_BYTES)) {
        return BEACON_ERR_WRONG_SIZE;
    }
    if (keyring->count == 0U) {
        return BEACON_ERR_AUTH_FAILED;
    }

    const uint8_t *nonce_ptr  = &raw_datagram.data[0];
    const uint8_t *cipher_ptr = &raw_datagram.data[UHURA_LAN_BEACON_NONCE_BYTES];
    const uint8_t *mac_ptr    =
        &raw_datagram.data[UHURA_LAN_BEACON_NONCE_BYTES + UHURA_LAN_BEACON_PLAIN_BYTES];

    uint8_t plain[UHURA_LAN_BEACON_PLAIN_BYTES];
    bool unlocked = false;
    uint8_t matched_idx = 0U;

    /* Bounded loop over max 4 configured Kringen (NASA Power of 10) */
    for (uint8_t k = 0U; (k < keyring->count) && (k < (uint8_t)UHURA_MAX_KRINGEN); ++k) {
        if (!keyring->keys[k].is_valid) {
            continue;
        }
        if (crypto_aead_unlock(
                plain,
                mac_ptr,
                keyring->keys[k].key_bytes,
                nonce_ptr,
                NULL,
                0U,
                cipher_ptr,
                sizeof(plain)) == 0) {
            unlocked    = true;
            matched_idx = k;
            break;
        }
    }

    if (!unlocked) {
        crypto_wipe(plain, sizeof(plain));
        return BEACON_ERR_AUTH_FAILED;
    }

    if ((plain[0] != (uint8_t)BEACON_INNER_MAGIC_0) ||
        (plain[1] != (uint8_t)BEACON_INNER_MAGIC_1) ||
        (plain[2] != (uint8_t)BEACON_INNER_MAGIC_2) ||
        (plain[3] != (uint8_t)BEACON_INNER_MAGIC_3) ||
        (plain[4] != (uint8_t)UHURA_LAN_BEACON_VERSION)) {
        crypto_wipe(plain, sizeof(plain));
        return BEACON_ERR_BAD_INNER_FORMAT;
    }

    const uint16_t audio_port = get_be16(&plain[6]);
    if (audio_port == 0U) {
        crypto_wipe(plain, sizeof(plain));
        return BEACON_ERR_BAD_INNER_FORMAT;
    }

    const NodeId claimed_id = { .val = get_be64(&plain[12]) };
    NodePublicKey pubkey;
    memcpy(pubkey.bytes, &plain[20], (size_t)UHURA_CRYPTO_KEY_BYTES);

    const NodeId actual_id = CryptoIdentity_node_id_from_pubkey(pubkey);
    if (claimed_id.val != actual_id.val) {
        crypto_wipe(plain, sizeof(plain));
        return BEACON_ERR_SPOOFED_NODE_ID;
    }

    out_info->sender_node_id      = actual_id;
    out_info->sender_pubkey       = pubkey;
    out_info->audio_port          = (UdpPort){ .port = audio_port };
    out_info->boot_salt           = (BootSessionSalt){ .val = get_be32(&plain[8]) };
    out_info->flags               = (LanBeaconFlags){ .bits = plain[5] };
    out_info->matched_kring_index = matched_idx;
    memcpy(out_info->station_name, &plain[52], (size_t)UHURA_LAN_BEACON_NAME_FIELD_LEN);
    out_info->station_name[UHURA_LAN_BEACON_NAME_FIELD_LEN] = '\0';

    crypto_wipe(plain, sizeof(plain));
    return BEACON_OK;
}
