#include "core/crypto_identity.h"

#include "monocypher.h"

#include <string.h>

static uint64_t load_be_u64(const uint8_t b[8]) {
    return ((uint64_t)b[0] << 56U) |
           ((uint64_t)b[1] << 48U) |
           ((uint64_t)b[2] << 40U) |
           ((uint64_t)b[3] << 32U) |
           ((uint64_t)b[4] << 24U) |
           ((uint64_t)b[5] << 16U) |
           ((uint64_t)b[6] << 8U)  |
           (uint64_t)b[7];
}

NODISCARD NodeId CryptoIdentity_node_id_from_pubkey(NodePublicKey pubkey) {
    static const uint8_t domain_prefix[] = "UHURA-NODEID-V2:";
    uint8_t digest[8];

    crypto_blake2b_ctx bctx;
    crypto_blake2b_init(&bctx, sizeof(digest));
    crypto_blake2b_update(&bctx, domain_prefix, sizeof(domain_prefix) - 1U);
    crypto_blake2b_update(&bctx, pubkey.bytes, sizeof(pubkey.bytes));
    crypto_blake2b_final(&bctx, digest);

    uint64_t id_val = load_be_u64(digest);
    if (id_val == 0ULL) {
        id_val = 1ULL; /* Reserve 0 for "none / invalid" */
    }
    return (NodeId){ .val = id_val };
}

NODISCARD NodeKeypair_Owned CryptoIdentity_keypair_from_seed(EntropySeed32 seed) {
    NodeKeypair_Owned kp;
    memset(&kp, 0, sizeof(kp));

    memcpy(kp.secret_bytes, seed.bytes, sizeof(kp.secret_bytes));
    crypto_x25519_public_key(kp.public_key.bytes, kp.secret_bytes);
    kp.node_id  = CryptoIdentity_node_id_from_pubkey(kp.public_key);
    kp.is_valid = true;

    crypto_wipe(&seed, sizeof(seed));
    return kp;
}

void NodeKeypair_wipe(NodeKeypair_Owned *self) {
    assert(self != NULL);
    crypto_wipe(self, sizeof(*self));
    self->is_valid = false;
}

void EntropySeed32_wipe(EntropySeed32 *self) {
    assert(self != NULL);
    crypto_wipe(self, sizeof(*self));
}

void NodeKeypair_move(NodeKeypair_Owned * restrict dst, NodeKeypair_Owned * restrict src) {
    assert(dst != NULL);
    assert(src != NULL);
    assert(dst != src);
    assert(src->is_valid);

    *dst = *src;
    crypto_wipe(src, sizeof(*src));
    src->is_valid = false;
    assert(dst->is_valid);
}

NODISCARD NodeCodeString CryptoIdentity_format_node_code(NodeId node_id) {
    static const char HEX_DIGITS[17] = "0123456789ABCDEF";
    NodeCodeString out;
    memset(&out, 0, sizeof(out));

    /* Format 64-bit NodeId as "XXXX-XXXX-XXXX-XXXX" (19 chars + NUL = 20B) */
    size_t write_pos = 0U;
    for (size_t nibble = 0U; nibble < 16U; ++nibble) {
        if ((nibble > 0U) && ((nibble & 3U) == 0U)) {
            out.chars[write_pos++] = '-';
        }
        const uint32_t shift = (uint32_t)((15U - nibble) * 4U);
        const size_t idx     = (size_t)((node_id.val >> shift) & 0x0FULL);
        out.chars[write_pos++] = HEX_DIGITS[idx];
    }
    out.chars[write_pos] = '\0';
    return out;
}

static int hex_nibble_value(uint8_t ch) {
    if ((ch >= (uint8_t)'0') && (ch <= (uint8_t)'9')) {
        return (int)(ch - (uint8_t)'0');
    }
    if ((ch >= (uint8_t)'A') && (ch <= (uint8_t)'F')) {
        return 10 + (int)(ch - (uint8_t)'A');
    }
    if ((ch >= (uint8_t)'a') && (ch <= (uint8_t)'f')) {
        return 10 + (int)(ch - (uint8_t)'a');
    }
    return -1;
}

NODISCARD CryptoError CryptoIdentity_parse_node_code(
    ByteSlice_Loaned text,
    NodeId *out_node_id
) {
    assert(out_node_id != NULL);
    *out_node_id = (NodeId){ .val = 0ULL };

    if ((text.data == NULL) || (text.len == 0U)) {
        return CRYPTO_ERR_PARSE_FAILED;
    }

    uint64_t acc = 0ULL;
    size_t hex_count = 0U;
    for (size_t i = 0U; i < text.len; ++i) {
        const uint8_t ch = text.data[i];
        if ((ch == (uint8_t)'-') || (ch == (uint8_t)' ')) {
            continue;
        }
        const int nib = hex_nibble_value(ch);
        if (nib < 0) {
            return CRYPTO_ERR_PARSE_FAILED;
        }
        acc = (acc << 4U) | (uint64_t)nib;
        hex_count += 1U;
        if (hex_count > 16U) {
            return CRYPTO_ERR_PARSE_FAILED;
        }
    }

    if ((hex_count != 16U) || (acc == 0ULL)) {
        return CRYPTO_ERR_PARSE_FAILED;
    }

    out_node_id->val = acc;
    return CRYPTO_OK;
}

NODISCARD KringKey_Owned KringKey_derive(ByteSlice_Loaned kring_name) {
    static const uint8_t domain_prefix[] = "UHURA-KRING-V2:";
    static const uint8_t default_kring[] = "thuis";

    const uint8_t *name_ptr = default_kring;
    size_t name_len         = sizeof(default_kring) - 1U;
    if ((kring_name.data != NULL) && (kring_name.len > 0U)) {
        name_ptr = kring_name.data;
        name_len = kring_name.len;
    }

    KringKey_Owned kk;
    memset(&kk, 0, sizeof(kk));

    crypto_blake2b_ctx bctx;
    crypto_blake2b_init(&bctx, sizeof(kk.key_bytes));
    crypto_blake2b_update(&bctx, domain_prefix, sizeof(domain_prefix) - 1U);
    crypto_blake2b_update(&bctx, name_ptr, name_len);
    crypto_blake2b_final(&bctx, kk.key_bytes);

    kk.is_valid = true;
    return kk;
}

void KringKey_wipe(KringKey_Owned *self) {
    assert(self != NULL);
    crypto_wipe(self, sizeof(*self));
    self->is_valid = false;
}

void KringKeyring_init(KringKeyring_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
}

NODISCARD CryptoError KringKeyring_add_kring(
    KringKeyring_Owned *ctx,
    ByteSlice_Loaned kring_name
) {
    assert(ctx != NULL);
    if (ctx->count >= (uint8_t)UHURA_MAX_KRINGEN) {
        return CRYPTO_ERR_KEYRING_FULL;
    }

    KringKey_Owned derived = KringKey_derive(kring_name);

    /* Deduplicate if identical kring was already added */
    for (uint8_t i = 0U; i < ctx->count; ++i) {
        if (crypto_verify32(ctx->keys[i].key_bytes, derived.key_bytes) == 0) {
            KringKey_wipe(&derived);
            return CRYPTO_OK;
        }
    }

    ctx->keys[ctx->count] = derived;
    ctx->count = (uint8_t)(ctx->count + 1U);
    KringKey_wipe(&derived);
    return CRYPTO_OK;
}

void KringKeyring_wipe(KringKeyring_Owned *ctx) {
    assert(ctx != NULL);
    crypto_wipe(ctx, sizeof(*ctx));
}

NODISCARD CryptoError CryptoIdentity_derive_session_key(
    const NodeKeypair_Owned *local_kp,
    NodePublicKey peer_pubkey,
    SharedSessionKey_Owned *out_session
) {
    assert(local_kp != NULL);
    assert(out_session != NULL);
    memset(out_session, 0, sizeof(*out_session));

    if (!local_kp->is_valid) {
        return CRYPTO_ERR_INVALID_KEYPAIR;
    }

    const NodeId peer_id = CryptoIdentity_node_id_from_pubkey(peer_pubkey);
    if ((peer_id.val == local_kp->node_id.val) &&
        (crypto_verify32(local_kp->public_key.bytes, peer_pubkey.bytes) == 0)) {
        return CRYPTO_ERR_SELF_KEY;
    }

    uint8_t raw_dh[UHURA_CRYPTO_KEY_BYTES];
    crypto_x25519(raw_dh, local_kp->secret_bytes, peer_pubkey.bytes);

    static const uint8_t zero32[UHURA_CRYPTO_KEY_BYTES] = {0};
    if (crypto_verify32(raw_dh, zero32) == 0) {
        crypto_wipe(raw_dh, sizeof(raw_dh));
        return CRYPTO_ERR_WEAK_PUBLIC_KEY;
    }

    /* Order public keys canonically so Alice->Bob and Bob->Alice derive identical keys */
    const uint8_t *pk_first  = local_kp->public_key.bytes;
    const uint8_t *pk_second = peer_pubkey.bytes;
    if (memcmp(pk_first, pk_second, (size_t)UHURA_CRYPTO_KEY_BYTES) > 0) {
        pk_first  = peer_pubkey.bytes;
        pk_second = local_kp->public_key.bytes;
    }

    static const uint8_t sess_domain[] = "UHURA-SESSION-V2:";
    uint8_t key_material[64];

    crypto_blake2b_ctx bctx;
    crypto_blake2b_init(&bctx, sizeof(key_material));
    crypto_blake2b_update(&bctx, sess_domain, sizeof(sess_domain) - 1U);
    crypto_blake2b_update(&bctx, raw_dh, sizeof(raw_dh));
    crypto_blake2b_update(&bctx, pk_first, (size_t)UHURA_CRYPTO_KEY_BYTES);
    crypto_blake2b_update(&bctx, pk_second, (size_t)UHURA_CRYPTO_KEY_BYTES);
    crypto_blake2b_final(&bctx, key_material);

    memcpy(out_session->aead_key, &key_material[0], (size_t)UHURA_CRYPTO_KEY_BYTES);
    memcpy(out_session->header_mask_key, &key_material[32], (size_t)UHURA_CRYPTO_KEY_BYTES);
    out_session->peer_node_id = peer_id;
    out_session->is_valid     = true;

    crypto_wipe(raw_dh, sizeof(raw_dh));
    crypto_wipe(key_material, sizeof(key_material));
    return CRYPTO_OK;
}

void SharedSessionKey_wipe(SharedSessionKey_Owned *self) {
    assert(self != NULL);
    crypto_wipe(self, sizeof(*self));
    self->is_valid = false;
}
