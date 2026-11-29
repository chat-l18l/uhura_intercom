#include "core/wire_crypto.h"

#include "monocypher.h"

#include <string.h>

enum {
    WIRE_V2_AD_BYTES = 16U /* UnmaskedOuter(12B) + SenderBootSalt(4B) */
};

static void put_be16(uint8_t *dst, uint16_t v) {
    assert(dst != NULL);
    dst[0] = (uint8_t)((v >> 8U) & 0xFFU);
    dst[1] = (uint8_t)(v & 0xFFU);
}

static void put_be32(uint8_t *dst, uint32_t v) {
    assert(dst != NULL);
    dst[0] = (uint8_t)((v >> 24U) & 0xFFU);
    dst[1] = (uint8_t)((v >> 16U) & 0xFFU);
    dst[2] = (uint8_t)((v >> 8U) & 0xFFU);
    dst[3] = (uint8_t)(v & 0xFFU);
}

static void put_be64(uint8_t *dst, uint64_t v) {
    assert(dst != NULL);
    put_be32(&dst[0], (uint32_t)((v >> 32U) & 0xFFFFFFFFULL));
    put_be32(&dst[4], (uint32_t)(v & 0xFFFFFFFFULL));
}

static uint16_t get_be16(const uint8_t *src) {
    assert(src != NULL);
    return (uint16_t)(((uint16_t)src[0] << 8U) | (uint16_t)src[1]);
}

static uint32_t get_be32(const uint8_t *src) {
    assert(src != NULL);
    return ((uint32_t)src[0] << 24U) |
           ((uint32_t)src[1] << 16U) |
           ((uint32_t)src[2] << 8U)  |
           (uint32_t)src[3];
}

static uint64_t get_be64(const uint8_t *src) {
    assert(src != NULL);
    const uint64_t hi = (uint64_t)get_be32(&src[0]);
    const uint64_t lo = (uint64_t)get_be32(&src[4]);
    return (hi << 32U) | lo;
}

NODISCARD static bool is_valid_kind_and_payload(
    PacketKind kind,
    size_t payload_len,
    const uint8_t *payload_ptr
) {
    const uint8_t rk = (uint8_t)kind;
    if ((rk < (uint8_t)PACKET_KIND_AUDIO) || (rk > (uint8_t)PACKET_KIND_LISTEN_ABORT)) {
        return false;
    }
    if (kind == PACKET_KIND_AUDIO) {
        return (payload_len > 0U) &&
               (payload_len <= (size_t)UHURA_MAX_OPUS_BYTES) &&
               (payload_ptr != NULL);
    }
    if ((kind == PACKET_KIND_LISTEN_CHALLENGE) || (kind == PACKET_KIND_LISTEN_CONFIRM)) {
        return (payload_len == (size_t)UHURA_CHALLENGE_NONCE_BYTES) &&
               (payload_ptr != NULL);
    }
    return (payload_len == 0U);
}

/* Builds directional & cold-boot collision-free 192-bit XChaCha20 nonce */
static void build_v2_nonce(
    uint8_t out_nonce[UHURA_CRYPTO_NONCE24_BYTES],
    NodeId sender_node_id,
    BootSessionSalt sender_boot_salt,
    PacketCounter counter
) {
    assert(out_nonce != NULL);
    put_be64(&out_nonce[0], sender_node_id.val);
    put_be32(&out_nonce[8], sender_boot_salt.val);
    put_be64(&out_nonce[12], counter.val);
    out_nonce[20] = 0x55U; /* 'U' */
    out_nonce[21] = 0x48U; /* 'H' */
    out_nonce[22] = 0x56U; /* 'V' */
    out_nonce[23] = 0x32U; /* '2' */
}

static void build_v2_associated_data(
    uint8_t out_ad[WIRE_V2_AD_BYTES],
    SenderShortId short_id,
    PacketCounter counter,
    BootSessionSalt sender_boot_salt
) {
    assert(out_ad != NULL);
    put_be32(&out_ad[0], short_id.val);
    put_be64(&out_ad[4], counter.val);
    put_be32(&out_ad[12], sender_boot_salt.val);
}

NODISCARD SenderShortId WireCrypto_short_id_from_node(NodeId node_id) {
    return (SenderShortId){
        .val = (uint32_t)((node_id.val >> 32U) & 0xFFFFFFFFULL)
    };
}

void ReplayWindow_init(ReplayWindow_Owned *win, BootSessionSalt initial_salt) {
    assert(win != NULL);
    win->highest_counter = 0ULL;
    win->bitmap          = 0ULL;
    win->peer_boot_salt  = initial_salt;
    win->is_initialized  = true;
}

void ReplayWindow_update_boot_salt(ReplayWindow_Owned *win, BootSessionSalt latest_salt) {
    assert(win != NULL);
    if (!win->is_initialized || (win->peer_boot_salt.val != latest_salt.val)) {
        ReplayWindow_init(win, latest_salt);
    }
}

NODISCARD bool ReplayWindow_check(const ReplayWindow_Owned *win, PacketCounter counter) {
    assert(win != NULL);
    if (!win->is_initialized || (counter.val == 0ULL)) {
        return false;
    }

    if (counter.val > win->highest_counter) {
        return true;
    }

    const uint64_t age = win->highest_counter - counter.val;
    if (age >= (uint64_t)UHURA_REPLAY_WINDOW_BITS) {
        return false;
    }

    const uint64_t mask = (1ULL << (uint32_t)age);
    return ((win->bitmap & mask) == 0ULL);
}

void ReplayWindow_accept(ReplayWindow_Owned *win, PacketCounter counter) {
    assert(win != NULL);
    assert(win->is_initialized);
    assert(counter.val > 0ULL);

    if (counter.val > win->highest_counter) {
        const uint64_t shift = counter.val - win->highest_counter;
        if (shift >= (uint64_t)UHURA_REPLAY_WINDOW_BITS) {
            win->bitmap = 1ULL;
        } else {
            win->bitmap = (win->bitmap << (uint32_t)shift) | 1ULL;
        }
        win->highest_counter = counter.val;
        return;
    }

    const uint64_t age = win->highest_counter - counter.val;
    if (age < (uint64_t)UHURA_REPLAY_WINDOW_BITS) {
        win->bitmap |= (1ULL << (uint32_t)age);
    }
}

NODISCARD ByteSlice_Loaned WireCryptoDecryptedPacket_loan_payload(
    const WireCryptoDecryptedPacket_Owned *self
) {
    assert(self != NULL);
    assert(self->is_valid);
    return (ByteSlice_Loaned){
        .data = self->payload,
        .len  = (size_t)self->payload_len
    };
}

NODISCARD WireCryptoError WireCrypto_seal(
    WireDatagram_Owned *out_datagram,
    WireCryptoSealParams params
) {
    assert(out_datagram != NULL);
    *out_datagram = (WireDatagram_Owned){0};

    if ((params.session == NULL) ||
        !params.session->is_valid ||
        (params.sender_node_id.val == 0ULL) ||
        (params.counter.val == 0ULL) ||
        !is_valid_kind_and_payload(params.kind, params.payload.len, params.payload.data)) {
        return WIRE_CRYPTO_ERR_INVALID_PARAMS;
    }

    /* 1. Assemble 16-byte inner header + payload plaintext */
    uint8_t plain[UHURA_WIRE_V2_INNER_BYTES + UHURA_MAX_OPUS_BYTES];
    const size_t plain_len = (size_t)UHURA_WIRE_V2_INNER_BYTES + params.payload.len;

    plain[0] = (uint8_t)UHURA_WIRE_V2_VERSION;
    plain[1] = (uint8_t)params.kind;
    plain[2] = params.flags.bits;
    plain[3] = 0U;
    put_be32(&plain[4], params.talk_session.id);
    put_be32(&plain[8], params.seq.num);
    put_be16(&plain[12], (uint16_t)params.payload.len);
    put_be16(&plain[14], 0U);

    if (params.payload.len > 0U) {
        memcpy(&plain[UHURA_WIRE_V2_INNER_BYTES], params.payload.data, params.payload.len);
    }

    /* 2. Build AEAD nonce & Associated Data (authenticates outer header + boot salt) */
    const SenderShortId short_id = WireCrypto_short_id_from_node(params.sender_node_id);

    uint8_t nonce[UHURA_CRYPTO_NONCE24_BYTES];
    build_v2_nonce(nonce, params.sender_node_id, params.sender_boot_salt, params.counter);

    uint8_t ad[WIRE_V2_AD_BYTES];
    build_v2_associated_data(ad, short_id, params.counter, params.sender_boot_salt);

    uint8_t *cipher_dst = &out_datagram->bytes[UHURA_WIRE_V2_OUTER_BYTES];
    uint8_t *mac_dst    = &out_datagram->bytes[UHURA_WIRE_V2_OUTER_BYTES + plain_len];

    crypto_aead_lock(
        cipher_dst,
        mac_dst,
        params.session->aead_key,
        nonce,
        ad,
        sizeof(ad),
        plain,
        plain_len
    );

    /* 3. QUIC-style Header Protection: mask bytes 0..11 with BLAKE2b(header_mask_key, mac_tag) */
    uint8_t mask[UHURA_WIRE_V2_OUTER_BYTES];
    crypto_blake2b_keyed(
        mask,
        sizeof(mask),
        params.session->header_mask_key,
        sizeof(params.session->header_mask_key),
        mac_dst,
        (size_t)UHURA_WIRE_V2_MAC_BYTES
    );

    /* ad[0..11] already holds unmasked [SenderShortId(4B) || PacketCounter(8B)] */
    for (size_t i = 0U; i < (size_t)UHURA_WIRE_V2_OUTER_BYTES; ++i) {
        out_datagram->bytes[i] = (uint8_t)(ad[i] ^ mask[i]);
    }

    crypto_wipe(plain, plain_len);
    crypto_wipe(mask, sizeof(mask));

    out_datagram->len = (uint16_t)(
        (size_t)UHURA_WIRE_V2_OUTER_BYTES + plain_len + (size_t)UHURA_WIRE_V2_MAC_BYTES
    );
    out_datagram->is_valid = true;

    assert(out_datagram->len >= (uint16_t)UHURA_WIRE_V2_MIN_BYTES);
    assert(out_datagram->len <= (uint16_t)UHURA_WIRE_V2_MAX_BYTES);
    return WIRE_CRYPTO_OK;
}

NODISCARD WireCryptoError WireCrypto_unmask_header(
    WireCryptoUnmaskParams params,
    WireCryptoUnmaskedHeader *out_hdr
) {
    assert(out_hdr != NULL);
    *out_hdr = (WireCryptoUnmaskedHeader){0};

    if ((params.session == NULL) || !params.session->is_valid || (params.raw_datagram.data == NULL)) {
        return WIRE_CRYPTO_ERR_INVALID_PARAMS;
    }

    /* Step 1 of DoS funnel: strict 44 .. 300 byte gate */
    if ((params.raw_datagram.len < (size_t)UHURA_WIRE_V2_MIN_BYTES) ||
        (params.raw_datagram.len > (size_t)UHURA_WIRE_V2_MAX_BYTES)) {
        return WIRE_CRYPTO_ERR_LENGTH_OUT_OF_RANGE;
    }

    const uint8_t *mac_ptr =
        &params.raw_datagram.data[params.raw_datagram.len - (size_t)UHURA_WIRE_V2_MAC_BYTES];

    uint8_t mask[UHURA_WIRE_V2_OUTER_BYTES];
    crypto_blake2b_keyed(
        mask,
        sizeof(mask),
        params.session->header_mask_key,
        sizeof(params.session->header_mask_key),
        mac_ptr,
        (size_t)UHURA_WIRE_V2_MAC_BYTES
    );

    uint8_t unmasked[UHURA_WIRE_V2_OUTER_BYTES];
    for (size_t i = 0U; i < (size_t)UHURA_WIRE_V2_OUTER_BYTES; ++i) {
        unmasked[i] = (uint8_t)(params.raw_datagram.data[i] ^ mask[i]);
    }

    out_hdr->sender_short_id = (SenderShortId){ .val = get_be32(&unmasked[0]) };
    out_hdr->counter         = (PacketCounter){ .val = get_be64(&unmasked[4]) };

    crypto_wipe(mask, sizeof(mask));
    return WIRE_CRYPTO_OK;
}

NODISCARD WireCryptoError WireCrypto_open(
    WireCryptoOpenParams params,
    WireCryptoDecryptedPacket_Owned *out_pkt
) {
    assert(out_pkt != NULL);
    *out_pkt = (WireCryptoDecryptedPacket_Owned){0};

    if ((params.session == NULL) ||
        !params.session->is_valid ||
        (params.raw_datagram.data == NULL) ||
        (params.expected_sender_id.val == 0ULL) ||
        (params.unmasked_counter.val == 0ULL)) {
        return WIRE_CRYPTO_ERR_INVALID_PARAMS;
    }

    if ((params.raw_datagram.len < (size_t)UHURA_WIRE_V2_MIN_BYTES) ||
        (params.raw_datagram.len > (size_t)UHURA_WIRE_V2_MAX_BYTES)) {
        return WIRE_CRYPTO_ERR_LENGTH_OUT_OF_RANGE;
    }

    const size_t cipher_len =
        params.raw_datagram.len - (size_t)UHURA_WIRE_V2_OUTER_BYTES - (size_t)UHURA_WIRE_V2_MAC_BYTES;
    const uint8_t *cipher_ptr = &params.raw_datagram.data[UHURA_WIRE_V2_OUTER_BYTES];
    const uint8_t *mac_ptr    = &params.raw_datagram.data[UHURA_WIRE_V2_OUTER_BYTES + cipher_len];

    const SenderShortId short_id = WireCrypto_short_id_from_node(params.expected_sender_id);

    uint8_t nonce[UHURA_CRYPTO_NONCE24_BYTES];
    build_v2_nonce(
        nonce,
        params.expected_sender_id,
        params.expected_sender_salt,
        params.unmasked_counter
    );

    uint8_t ad[WIRE_V2_AD_BYTES];
    build_v2_associated_data(
        ad,
        short_id,
        params.unmasked_counter,
        params.expected_sender_salt
    );

    uint8_t plain[UHURA_WIRE_V2_INNER_BYTES + UHURA_MAX_OPUS_BYTES];
    const int auth_rc = crypto_aead_unlock(
        plain,
        mac_ptr,
        params.session->aead_key,
        nonce,
        ad,
        sizeof(ad),
        cipher_ptr,
        cipher_len
    );
    if (auth_rc != 0) {
        crypto_wipe(plain, cipher_len);
        return WIRE_CRYPTO_ERR_AUTH_FAILED;
    }

    const uint8_t version       = plain[0];
    const uint8_t raw_kind      = plain[1];
    const uint8_t flag_bits     = plain[2];
    const uint32_t session_id   = get_be32(&plain[4]);
    const uint32_t seq_num      = get_be32(&plain[8]);
    const uint16_t payload_len  = get_be16(&plain[12]);
    const size_t expected_plain = (size_t)UHURA_WIRE_V2_INNER_BYTES + (size_t)payload_len;

    if ((version != (uint8_t)UHURA_WIRE_V2_VERSION) ||
        (expected_plain != cipher_len) ||
        !is_valid_kind_and_payload(
            (PacketKind)raw_kind,
            (size_t)payload_len,
            (payload_len > 0U) ? &plain[UHURA_WIRE_V2_INNER_BYTES] : NULL
        )) {
        crypto_wipe(plain, cipher_len);
        return WIRE_CRYPTO_ERR_BAD_INNER_FORMAT;
    }

    out_pkt->kind        = (PacketKind)raw_kind;
    out_pkt->flags       = (WireFlags){ .bits = flag_bits };
    out_pkt->session     = (TalkSessionId){ .id = session_id };
    out_pkt->seq         = (SeqNum){ .num = seq_num };
    out_pkt->payload_len = payload_len;
    if (payload_len > 0U) {
        memcpy(out_pkt->payload, &plain[UHURA_WIRE_V2_INNER_BYTES], (size_t)payload_len);
    }
    out_pkt->is_valid = true;

    crypto_wipe(plain, cipher_len);
    return WIRE_CRYPTO_OK;
}
