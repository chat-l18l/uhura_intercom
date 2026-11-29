#include "core/switchboard_proto.h"

#include "monocypher.h"

#include <string.h>

enum {
    SB_CARD_MAGIC_0 = 0x55U, /* 'U' */
    SB_CARD_MAGIC_1 = 0x48U, /* 'H' */
    SB_CARD_MAGIC_2 = 0x43U, /* 'C' */
    SB_CARD_MAGIC_3 = 0x44U, /* 'D' */
    SB_PROTO_VER    = 0x02U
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

static int hex_nib(uint8_t c) {
    if ((c >= (uint8_t)'0') && (c <= (uint8_t)'9')) {
        return (int)(c - (uint8_t)'0');
    }
    if ((c >= (uint8_t)'A') && (c <= (uint8_t)'F')) {
        return 10 + (int)(c - (uint8_t)'A');
    }
    if ((c >= (uint8_t)'a') && (c <= (uint8_t)'f')) {
        return 10 + (int)(c - (uint8_t)'a');
    }
    return -1;
}

static void compute_blind_tag8(
    uint8_t out_tag[UHURA_SB_OUTER_BLIND_TAG_BYTES],
    const SbAuthKey_Owned *sb_auth_key,
    const uint8_t nonce24[UHURA_SB_OUTER_NONCE_BYTES]
) {
    crypto_blake2b_keyed(
        out_tag,
        (size_t)UHURA_SB_OUTER_BLIND_TAG_BYTES,
        sb_auth_key->auth_key,
        sizeof(sb_auth_key->auth_key),
        nonce24,
        (size_t)UHURA_SB_OUTER_NONCE_BYTES
    );
}

NODISCARD SbAuthKey_Owned SbProto_derive_auth_key(ByteSlice_Loaned kring_name) {
    static const uint8_t domain[]        = "UHURA-SB-AUTH-V2:";
    static const uint8_t default_kring[] = "thuis";

    const uint8_t *ptr = default_kring;
    size_t len         = sizeof(default_kring) - 1U;
    if ((kring_name.data != NULL) && (kring_name.len > 0U)) {
        ptr = kring_name.data;
        len = kring_name.len;
    }

    SbAuthKey_Owned out;
    memset(&out, 0, sizeof(out));

    crypto_blake2b_ctx bctx;
    crypto_blake2b_init(&bctx, sizeof(out.auth_key));
    crypto_blake2b_update(&bctx, domain, sizeof(domain) - 1U);
    crypto_blake2b_update(&bctx, ptr, len);
    crypto_blake2b_final(&bctx, out.auth_key);

    out.is_valid = true;
    return out;
}

void SbAuthKey_wipe(SbAuthKey_Owned *self) {
    assert(self != NULL);
    crypto_wipe(self, sizeof(*self));
    self->is_valid = false;
}

NODISCARD SbAuthTokenHex SbProto_format_auth_token(const SbAuthKey_Owned *self) {
    assert(self != NULL);
    assert(self->is_valid);
    static const char HEX[17] = "0123456789abcdef";

    SbAuthTokenHex out;
    memset(&out, 0, sizeof(out));
    for (size_t i = 0U; i < (size_t)UHURA_CRYPTO_KEY_BYTES; ++i) {
        out.chars[i * 2U]        = HEX[(self->auth_key[i] >> 4U) & 0x0FU];
        out.chars[(i * 2U) + 1U] = HEX[self->auth_key[i] & 0x0FU];
    }
    out.chars[64] = '\0';
    return out;
}

NODISCARD SbProtoError SbProto_parse_auth_token(
    ByteSlice_Loaned hex_text,
    SbAuthKey_Owned *out_key
) {
    assert(out_key != NULL);
    memset(out_key, 0, sizeof(*out_key));

    if ((hex_text.data == NULL) || (hex_text.len != 64U)) {
        return SB_PROTO_ERR_BAD_FORMAT;
    }

    for (size_t i = 0U; i < 32U; ++i) {
        const int hi = hex_nib(hex_text.data[i * 2U]);
        const int lo = hex_nib(hex_text.data[(i * 2U) + 1U]);
        if ((hi < 0) || (lo < 0)) {
            crypto_wipe(out_key, sizeof(*out_key));
            return SB_PROTO_ERR_BAD_FORMAT;
        }
        out_key->auth_key[i] = (uint8_t)(((uint8_t)hi << 4U) | (uint8_t)lo);
    }

    out_key->is_valid = true;
    return SB_PROTO_OK;
}

NODISCARD SbCookie16 SbProto_compute_stateless_cookie(
    SbServerSecret32 server_secret,
    SbUdpEndpoint client_wan,
    const SbAuthKey_Owned *sb_auth_key
) {
    assert(sb_auth_key != NULL);
    assert(sb_auth_key->is_valid);

    uint8_t msg[38];
    put_be32(&msg[0], client_wan.ip.addr_be);
    put_be16(&msg[4], client_wan.port.port);
    memcpy(&msg[6], sb_auth_key->auth_key, 32U);

    SbCookie16 cookie;
    memset(&cookie, 0, sizeof(cookie));
    crypto_blake2b_keyed(
        cookie.bytes,
        sizeof(cookie.bytes),
        server_secret.bytes,
        sizeof(server_secret.bytes),
        msg,
        sizeof(msg)
    );
    cookie.has_cookie = true;
    crypto_wipe(msg, sizeof(msg));
    return cookie;
}

NODISCARD ByteSlice_Loaned SbWirePacket_loan(const SbWirePacket_Owned *self) {
    assert(self != NULL);
    assert(self->is_valid);
    return (ByteSlice_Loaned){
        .data = self->bytes,
        .len  = (size_t)self->len
    };
}

void SbWirePacket_move(SbWirePacket_Owned * restrict dst, SbWirePacket_Owned * restrict src) {
    assert(dst != NULL);
    assert(src != NULL);
    assert(dst != src);
    assert(src->is_valid);

    *dst = *src;
    *src = (SbWirePacket_Owned){0};
}

/* =========================================================================
 * End-to-End Kring NodeCard (112 bytes: 24B Nonce + 72B Cipher + 16B MAC)
 * ========================================================================= */
NODISCARD SbProtoError SbNodeCard_seal(
    SbNodeCard_Owned *out_card,
    SbNodeCardSealParams params
) {
    assert(out_card != NULL);
    *out_card = (SbNodeCard_Owned){0};

    if ((params.kring_key == NULL) ||
        !params.kring_key->is_valid ||
        (params.sender_node_id.val == 0ULL)) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }

    const NodeId expected = CryptoIdentity_node_id_from_pubkey(params.sender_pubkey);
    if (expected.val != params.sender_node_id.val) {
        return SB_PROTO_ERR_SPOOFED_NODE_ID;
    }

    uint8_t plain[UHURA_SB_CARD_PLAIN_BYTES];
    memset(plain, 0, sizeof(plain));

    plain[0] = (uint8_t)SB_CARD_MAGIC_0;
    plain[1] = (uint8_t)SB_CARD_MAGIC_1;
    plain[2] = (uint8_t)SB_CARD_MAGIC_2;
    plain[3] = (uint8_t)SB_CARD_MAGIC_3;
    plain[4] = (uint8_t)SB_PROTO_VER;
    plain[5] = 0U;
    put_be16(&plain[6], params.lan_endpoint.port.port);
    put_be32(&plain[8], params.lan_endpoint.ip.addr_be);
    put_be32(&plain[12], params.boot_salt.val);
    put_be64(&plain[16], params.sender_node_id.val);
    memcpy(&plain[24], params.sender_pubkey.bytes, 32U);

    if (params.station_name != NULL) {
        for (size_t i = 0U; i < 16U; ++i) {
            if (params.station_name[i] == '\0') {
                break;
            }
            plain[56U + i] = (uint8_t)params.station_name[i];
        }
    }

    memcpy(&out_card->bytes[0], params.nonce.bytes, 24U);
    crypto_aead_lock(
        &out_card->bytes[24],
        &out_card->bytes[24U + UHURA_SB_CARD_PLAIN_BYTES],
        params.kring_key->key_bytes,
        params.nonce.bytes,
        NULL,
        0U,
        plain,
        sizeof(plain)
    );

    crypto_wipe(plain, sizeof(plain));
    out_card->is_valid = true;
    return SB_PROTO_OK;
}

NODISCARD SbProtoError SbNodeCard_open(
    const KringKey_Owned *kring_key,
    const SbNodeCard_Owned *card,
    SbNodeCardInfo *out_info
) {
    assert(out_info != NULL);
    memset(out_info, 0, sizeof(*out_info));

    if ((kring_key == NULL) || !kring_key->is_valid || (card == NULL) || !card->is_valid) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }

    uint8_t plain[UHURA_SB_CARD_PLAIN_BYTES];
    const int rc = crypto_aead_unlock(
        plain,
        &card->bytes[24U + UHURA_SB_CARD_PLAIN_BYTES],
        kring_key->key_bytes,
        &card->bytes[0],
        NULL,
        0U,
        &card->bytes[24],
        sizeof(plain)
    );
    if (rc != 0) {
        crypto_wipe(plain, sizeof(plain));
        return SB_PROTO_ERR_AUTH_FAILED;
    }

    if ((plain[0] != (uint8_t)SB_CARD_MAGIC_0) ||
        (plain[1] != (uint8_t)SB_CARD_MAGIC_1) ||
        (plain[2] != (uint8_t)SB_CARD_MAGIC_2) ||
        (plain[3] != (uint8_t)SB_CARD_MAGIC_3) ||
        (plain[4] != (uint8_t)SB_PROTO_VER)) {
        crypto_wipe(plain, sizeof(plain));
        return SB_PROTO_ERR_BAD_FORMAT;
    }

    const NodeId claimed_id = { .val = get_be64(&plain[16]) };
    NodePublicKey pub;
    memcpy(pub.bytes, &plain[24], 32U);

    const NodeId expected_id = CryptoIdentity_node_id_from_pubkey(pub);
    if ((claimed_id.val == 0ULL) || (claimed_id.val != expected_id.val)) {
        crypto_wipe(plain, sizeof(plain));
        return SB_PROTO_ERR_SPOOFED_NODE_ID;
    }

    out_info->node_id                   = claimed_id;
    out_info->pubkey                    = pub;
    out_info->boot_salt                 = (BootSessionSalt){ .val = get_be32(&plain[12]) };
    out_info->lan_endpoint.ip.addr_be   = get_be32(&plain[8]);
    out_info->lan_endpoint.port.port    = get_be16(&plain[6]);
    for (size_t i = 0U; i < 16U; ++i) {
        out_info->station_name[i] = (char)plain[56U + i];
    }
    out_info->station_name[16] = '\0';

    crypto_wipe(plain, sizeof(plain));
    return SB_PROTO_OK;
}

/* =========================================================================
 * Switchboard Outer Envelope Helpers
 * ========================================================================= */
NODISCARD bool SbProto_matches_kring_tag(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet
) {
    if ((sb_auth_key == NULL) ||
        !sb_auth_key->is_valid ||
        (raw_packet.data == NULL) ||
        (raw_packet.len < ((size_t)UHURA_SB_OUTER_PREFIX_BYTES + (size_t)UHURA_CRYPTO_MAC_BYTES + 4U))) {
        return false;
    }

    uint8_t expected_tag[8];
    compute_blind_tag8(expected_tag, sb_auth_key, &raw_packet.data[0]);

    uint8_t diff = 0U;
    for (size_t i = 0U; i < 8U; ++i) {
        diff |= (uint8_t)(expected_tag[i] ^ raw_packet.data[24U + i]);
    }
    crypto_wipe(expected_tag, sizeof(expected_tag));
    return (diff == 0U);
}

static void seal_outer_envelope(
    SbWirePacket_Owned *out_pkt,
    const SbAuthKey_Owned *sb_auth_key,
    RandomNonce24 outer_nonce,
    const uint8_t *plain,
    size_t plain_len
) {
    memcpy(&out_pkt->bytes[0], outer_nonce.bytes, 24U);
    compute_blind_tag8(&out_pkt->bytes[24], sb_auth_key, outer_nonce.bytes);

    /* Prefix [Nonce(24B) || BlindTag(8B)] is passed as Associated Data */
    uint8_t *cipher_dst = &out_pkt->bytes[UHURA_SB_OUTER_PREFIX_BYTES];
    uint8_t *mac_dst    = &out_pkt->bytes[UHURA_SB_OUTER_PREFIX_BYTES + plain_len];

    crypto_aead_lock(
        cipher_dst,
        mac_dst,
        sb_auth_key->auth_key,
        outer_nonce.bytes,
        &out_pkt->bytes[0],
        (size_t)UHURA_SB_OUTER_PREFIX_BYTES,
        plain,
        plain_len
    );

    out_pkt->len      = (uint16_t)((size_t)UHURA_SB_OUTER_PREFIX_BYTES + plain_len + 16U);
    out_pkt->is_valid = true;
}

NODISCARD SbProtoError SbProto_seal_register(
    SbWirePacket_Owned *out_pkt,
    NodeId sender_node_id,
    SbRegisterSealParams params
) {
    assert(out_pkt != NULL);
    *out_pkt = (SbWirePacket_Owned){0};

    if ((params.sb_auth_key == NULL) ||
        !params.sb_auth_key->is_valid ||
        (params.self_card == NULL) ||
        !params.self_card->is_valid ||
        (sender_node_id.val == 0ULL)) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }

    uint8_t plain[UHURA_SB_REGISTER_PLAIN_BYTES];
    memset(plain, 0, sizeof(plain));
    plain[0] = (uint8_t)SB_PROTO_VER;
    plain[1] = (uint8_t)SB_PKT_REGISTER;
    plain[2] = params.cookie_echo.has_cookie ? 1U : 0U;
    plain[3] = 0U;
    put_be64(&plain[4], sender_node_id.val);
    if (params.cookie_echo.has_cookie) {
        memcpy(&plain[12], params.cookie_echo.bytes, 16U);
    }
    memcpy(&plain[28], params.self_card->bytes, (size_t)UHURA_SB_CARD_BYTES);

    seal_outer_envelope(out_pkt, params.sb_auth_key, params.outer_nonce, plain, sizeof(plain));
    crypto_wipe(plain, sizeof(plain));
    return SB_PROTO_OK;
}

NODISCARD SbProtoError SbProto_open_register(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet,
    SbRegisterParsed_Owned *out_reg
) {
    assert(out_reg != NULL);
    memset(out_reg, 0, sizeof(*out_reg));

    /* Exact wire length of SB_REGISTER: 32 + 140 + 16 = 188 bytes */
    if ((sb_auth_key == NULL) || !sb_auth_key->is_valid || (raw_packet.data == NULL)) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }
    if (raw_packet.len != (size_t)UHURA_SB_REGISTER_BYTES) {
        return SB_PROTO_ERR_LENGTH;
    }
    if (!SbProto_matches_kring_tag(sb_auth_key, raw_packet)) {
        return SB_PROTO_ERR_TAG_MISMATCH;
    }

    uint8_t plain[UHURA_SB_REGISTER_PLAIN_BYTES];
    const int rc = crypto_aead_unlock(
        plain,
        &raw_packet.data[32U + sizeof(plain)],
        sb_auth_key->auth_key,
        &raw_packet.data[0],
        &raw_packet.data[0],
        32U,
        &raw_packet.data[32U],
        sizeof(plain)
    );
    if (rc != 0) {
        crypto_wipe(plain, sizeof(plain));
        return SB_PROTO_ERR_AUTH_FAILED;
    }

    if ((plain[0] != (uint8_t)SB_PROTO_VER) || (plain[1] != (uint8_t)SB_PKT_REGISTER)) {
        crypto_wipe(plain, sizeof(plain));
        return SB_PROTO_ERR_BAD_FORMAT;
    }

    const NodeId nid = { .val = get_be64(&plain[4]) };
    if (nid.val == 0ULL) {
        crypto_wipe(plain, sizeof(plain));
        return SB_PROTO_ERR_BAD_FORMAT;
    }

    out_reg->claimed_node_id        = nid;
    out_reg->cookie_echo.has_cookie = (plain[2] != 0U);
    if (out_reg->cookie_echo.has_cookie) {
        memcpy(out_reg->cookie_echo.bytes, &plain[12], 16U);
    }
    memcpy(out_reg->card.bytes, &plain[28], (size_t)UHURA_SB_CARD_BYTES);
    out_reg->card.is_valid = true;

    crypto_wipe(plain, sizeof(plain));
    return SB_PROTO_OK;
}

NODISCARD SbProtoError SbProto_seal_challenge(
    SbWirePacket_Owned *out_pkt,
    SbChallengeSealParams params
) {
    assert(out_pkt != NULL);
    *out_pkt = (SbWirePacket_Owned){0};

    if ((params.sb_auth_key == NULL) ||
        !params.sb_auth_key->is_valid ||
        !params.expected_cookie.has_cookie) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }

    uint8_t plain[UHURA_SB_CHALLENGE_PLAIN_BYTES];
    plain[0] = (uint8_t)SB_PROTO_VER;
    plain[1] = (uint8_t)SB_PKT_COOKIE_CHALLENGE;
    plain[2] = 0U;
    plain[3] = 0U;
    memcpy(&plain[4], params.expected_cookie.bytes, 16U);

    seal_outer_envelope(out_pkt, params.sb_auth_key, params.outer_nonce, plain, sizeof(plain));
    assert(out_pkt->len == (uint16_t)UHURA_SB_CHALLENGE_BYTES);
    crypto_wipe(plain, sizeof(plain));
    return SB_PROTO_OK;
}

NODISCARD SbProtoError SbProto_seal_peer_list(
    SbWirePacket_Owned *out_pkt,
    SbPeerListSealParams params
) {
    assert(out_pkt != NULL);
    *out_pkt = (SbWirePacket_Owned){0};

    if ((params.sb_auth_key == NULL) ||
        !params.sb_auth_key->is_valid ||
        (params.peer_count > (uint8_t)UHURA_SB_MAX_PEERS_IN_LIST) ||
        ((params.peer_count > 0U) && (params.peers == NULL))) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }

    uint8_t plain[UHURA_SB_PEER_LIST_HDR_BYTES + (UHURA_SB_MAX_PEERS_IN_LIST * UHURA_SB_PEER_ENTRY_BYTES)];
    const size_t plain_len =
        (size_t)UHURA_SB_PEER_LIST_HDR_BYTES +
        ((size_t)params.peer_count * (size_t)UHURA_SB_PEER_ENTRY_BYTES);

    plain[0] = (uint8_t)SB_PROTO_VER;
    plain[1] = (uint8_t)SB_PKT_PEER_LIST;
    plain[2] = params.peer_count;
    plain[3] = 0U;

    size_t off = (size_t)UHURA_SB_PEER_LIST_HDR_BYTES;
    for (uint8_t i = 0U; i < params.peer_count; ++i) {
        put_be32(&plain[off], params.peers[i].wan_endpoint.ip.addr_be);
        put_be16(&plain[off + 4U], params.peers[i].wan_endpoint.port.port);
        memcpy(&plain[off + 6U], params.peers[i].card.bytes, (size_t)UHURA_SB_CARD_BYTES);
        off += (size_t)UHURA_SB_PEER_ENTRY_BYTES;
    }

    seal_outer_envelope(out_pkt, params.sb_auth_key, params.outer_nonce, plain, plain_len);
    crypto_wipe(plain, plain_len);
    return SB_PROTO_OK;
}

NODISCARD SbProtoError SbProto_open_server_reply(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet,
    SbServerReply_Owned *out_reply
) {
    assert(out_reply != NULL);
    memset(out_reply, 0, sizeof(*out_reply));

    if ((sb_auth_key == NULL) || !sb_auth_key->is_valid || (raw_packet.data == NULL)) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }
    if ((raw_packet.len < 52U) || (raw_packet.len > (size_t)UHURA_SB_MAX_PACKET_BYTES)) {
        return SB_PROTO_ERR_LENGTH;
    }
    if (!SbProto_matches_kring_tag(sb_auth_key, raw_packet)) {
        return SB_PROTO_ERR_TAG_MISMATCH;
    }

    const size_t cipher_len = raw_packet.len - 32U - 16U;
    uint8_t plain[UHURA_SB_MAX_PACKET_BYTES];

    const int rc = crypto_aead_unlock(
        plain,
        &raw_packet.data[32U + cipher_len],
        sb_auth_key->auth_key,
        &raw_packet.data[0],
        &raw_packet.data[0],
        32U,
        &raw_packet.data[32U],
        cipher_len
    );
    if (rc != 0) {
        crypto_wipe(plain, cipher_len);
        return SB_PROTO_ERR_AUTH_FAILED;
    }

    if (plain[0] != (uint8_t)SB_PROTO_VER) {
        crypto_wipe(plain, cipher_len);
        return SB_PROTO_ERR_BAD_FORMAT;
    }

    const uint8_t kind = plain[1];
    if (kind == (uint8_t)SB_PKT_COOKIE_CHALLENGE) {
        if (cipher_len != (size_t)UHURA_SB_CHALLENGE_PLAIN_BYTES) {
            crypto_wipe(plain, cipher_len);
            return SB_PROTO_ERR_BAD_FORMAT;
        }
        out_reply->kind                        = SB_PKT_COOKIE_CHALLENGE;
        out_reply->challenge_cookie.has_cookie = true;
        memcpy(out_reply->challenge_cookie.bytes, &plain[4], 16U);
        crypto_wipe(plain, cipher_len);
        return SB_PROTO_OK;
    }

    if (kind == (uint8_t)SB_PKT_PEER_LIST) {
        const uint8_t count = plain[2];
        const size_t expected_len =
            (size_t)UHURA_SB_PEER_LIST_HDR_BYTES +
            ((size_t)count * (size_t)UHURA_SB_PEER_ENTRY_BYTES);
        if ((count > (uint8_t)UHURA_SB_MAX_PEERS_IN_LIST) || (cipher_len != expected_len)) {
            crypto_wipe(plain, cipher_len);
            return SB_PROTO_ERR_BAD_FORMAT;
        }

        out_reply->kind       = SB_PKT_PEER_LIST;
        out_reply->peer_count = count;
        size_t off = (size_t)UHURA_SB_PEER_LIST_HDR_BYTES;
        for (uint8_t i = 0U; i < count; ++i) {
            out_reply->peers[i].wan_endpoint.ip.addr_be   = get_be32(&plain[off]);
            out_reply->peers[i].wan_endpoint.port.port    = get_be16(&plain[off + 4U]);
            memcpy(out_reply->peers[i].card.bytes, &plain[off + 6U], (size_t)UHURA_SB_CARD_BYTES);
            out_reply->peers[i].card.is_valid             = true;
            off += (size_t)UHURA_SB_PEER_ENTRY_BYTES;
        }

        crypto_wipe(plain, cipher_len);
        return SB_PROTO_OK;
    }

    crypto_wipe(plain, cipher_len);
    return SB_PROTO_ERR_BAD_FORMAT;
}

/* =========================================================================
 * Blind 16-Byte Relay Envelope (Zero-Magic, O(1), 0 Inner Decryption)
 *
 * Uses the inner 'UHUR' v2 packet's unique 16-byte Poly1305 tag to derive a
 * per-packet 16B keyed BLAKE2b stream:
 *   - stream[0..7]  masks DestNodeId (8B)
 *   - stream[8..15] authenticates DestNodeId + inner packet under SwitchboardAuthKey
 * ========================================================================= */
static void compute_relay_stream16(
    uint8_t out_stream[16],
    const SbAuthKey_Owned *sb_auth_key,
    const uint8_t inner_mac16[16]
) {
    static const uint8_t rel_domain[8] = { 'U', 'H', 'S', 'B', 'R', 'E', 'L', '2' };
    uint8_t msg[24];
    memcpy(&msg[0], rel_domain, 8U);
    memcpy(&msg[8], inner_mac16, 16U);

    crypto_blake2b_keyed(
        out_stream,
        16U,
        sb_auth_key->auth_key,
        sizeof(sb_auth_key->auth_key),
        msg,
        sizeof(msg)
    );
    crypto_wipe(msg, sizeof(msg));
}

NODISCARD SbProtoError SbProto_wrap_relay(
    SbWirePacket_Owned *out_pkt,
    SbRelayWrapParams params
) {
    assert(out_pkt != NULL);
    *out_pkt = (SbWirePacket_Owned){0};

    if ((params.sb_auth_key == NULL) ||
        !params.sb_auth_key->is_valid ||
        (params.dest_node_id.val == 0ULL) ||
        (params.inner_v2_datagram.data == NULL)) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }
    if ((params.inner_v2_datagram.len < (size_t)UHURA_WIRE_V2_MIN_BYTES) ||
        (params.inner_v2_datagram.len > (size_t)UHURA_WIRE_V2_MAX_BYTES)) {
        return SB_PROTO_ERR_LENGTH;
    }

    const uint8_t *inner_mac =
        &params.inner_v2_datagram.data[params.inner_v2_datagram.len - 16U];

    uint8_t stream[16];
    compute_relay_stream16(stream, params.sb_auth_key, inner_mac);

    uint8_t dest_be[8];
    put_be64(dest_be, params.dest_node_id.val);

    uint8_t masked_dest[8];
    for (size_t i = 0U; i < 8U; ++i) {
        masked_dest[i]          = (uint8_t)(dest_be[i] ^ stream[i]);
        out_pkt->bytes[i]       = masked_dest[i];
    }

    /* Bind DestNodeId into the 8B MAC tag so an attacker cannot redirect a relayed packet! */
    uint8_t tag_input[24];
    memcpy(&tag_input[0], dest_be, 8U);
    memcpy(&tag_input[8], inner_mac, 16U);
    crypto_blake2b_keyed(
        &out_pkt->bytes[8],
        8U,
        params.sb_auth_key->auth_key,
        sizeof(params.sb_auth_key->auth_key),
        tag_input,
        sizeof(tag_input)
    );

    memcpy(&out_pkt->bytes[16], params.inner_v2_datagram.data, params.inner_v2_datagram.len);
    out_pkt->len      = (uint16_t)(16U + params.inner_v2_datagram.len);
    out_pkt->is_valid = true;

    crypto_wipe(stream, sizeof(stream));
    crypto_wipe(tag_input, sizeof(tag_input));
    return SB_PROTO_OK;
}

NODISCARD SbProtoError SbProto_unwrap_relay(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet,
    SbRelayUnwrapped_Loaned *out_unwrapped
) {
    assert(out_unwrapped != NULL);
    *out_unwrapped = (SbRelayUnwrapped_Loaned){0};

    if ((sb_auth_key == NULL) || !sb_auth_key->is_valid || (raw_packet.data == NULL)) {
        return SB_PROTO_ERR_INVALID_PARAMS;
    }
    if ((raw_packet.len < (size_t)UHURA_SB_RELAY_MIN_BYTES) ||
        (raw_packet.len > (size_t)UHURA_SB_RELAY_MAX_BYTES)) {
        return SB_PROTO_ERR_LENGTH;
    }

    const size_t inner_len   = raw_packet.len - 16U;
    const uint8_t *inner_ptr = &raw_packet.data[16];
    const uint8_t *inner_mac = &inner_ptr[inner_len - 16U];

    uint8_t stream[16];
    compute_relay_stream16(stream, sb_auth_key, inner_mac);

    uint8_t dest_be[8];
    for (size_t i = 0U; i < 8U; ++i) {
        dest_be[i] = (uint8_t)(raw_packet.data[i] ^ stream[i]);
    }

    uint8_t expected_tag[8];
    uint8_t tag_input[24];
    memcpy(&tag_input[0], dest_be, 8U);
    memcpy(&tag_input[8], inner_mac, 16U);
    crypto_blake2b_keyed(
        expected_tag,
        8U,
        sb_auth_key->auth_key,
        sizeof(sb_auth_key->auth_key),
        tag_input,
        sizeof(tag_input)
    );

    uint8_t diff = 0U;
    for (size_t i = 0U; i < 8U; ++i) {
        diff |= (uint8_t)(expected_tag[i] ^ raw_packet.data[8U + i]);
    }

    crypto_wipe(stream, sizeof(stream));
    crypto_wipe(expected_tag, sizeof(expected_tag));
    crypto_wipe(tag_input, sizeof(tag_input));

    if (diff != 0U) {
        return SB_PROTO_ERR_AUTH_FAILED;
    }

    const NodeId dest_id = { .val = get_be64(dest_be) };
    if (dest_id.val == 0ULL) {
        return SB_PROTO_ERR_BAD_FORMAT;
    }

    out_unwrapped->dest_node_id = dest_id;
    out_unwrapped->inner_v2_datagram = (ByteSlice_Loaned){
        .data = inner_ptr,
        .len  = inner_len
    };
    return SB_PROTO_OK;
}
