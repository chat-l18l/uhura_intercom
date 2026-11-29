#include "core/switchboard_engine.h"

#include "monocypher.h"

#include <string.h>

enum {
    TOKENS_ONE_PKT_Q8    = 256U,
    MAX_BURST_TOKENS_Q8  = UHURA_SB_MAX_BURST_PKTS * 256U,
    BUCKET_STALE_IDLE_US = 10000000ULL /* 10 seconds */
};

static void copy_label_bounded(char dst[UHURA_SB_LABEL_MAX], const char *src) {
    memset(dst, 0, (size_t)UHURA_SB_LABEL_MAX);
    if (src == NULL) {
        return;
    }
    for (size_t i = 0U; i < ((size_t)UHURA_SB_LABEL_MAX - 1U); ++i) {
        if (src[i] == '\0') {
            break;
        }
        dst[i] = src[i];
    }
}

NODISCARD static uint32_t hash_ipv4(Ipv4BigEndian ip) {
    uint32_t x = ip.addr_be ^ 0x9E3779B9U;
    x ^= (x >> 16U);
    x *= 0x85EBCA6BU;
    x ^= (x >> 13U);
    return x;
}

NODISCARD static bool endpoints_equal(SbUdpEndpoint a, SbUdpEndpoint b) {
    return (a.ip.addr_be == b.ip.addr_be) && (a.port.port == b.port.port);
}

NODISCARD static bool is_peer_fresh(const SbRegisteredPeer_Owned *peer, MonotonicTimeUs now) {
    if (!peer->is_active) {
        return false;
    }
    if (now.us <= peer->last_seen.us) {
        return true;
    }
    return (now.us - peer->last_seen.us) <= (uint64_t)UHURA_SB_PEER_EXPIRY_US;
}

static void prune_kring_peers(SbKringSlot_Owned *kr, MonotonicTimeUs now) {
    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_PEERS_PER_KRING; ++i) {
        if (kr->peers[i].is_active && !is_peer_fresh(&kr->peers[i], now)) {
            memset(&kr->peers[i], 0, sizeof(kr->peers[i]));
        }
    }
}

/* 4-way set-associative per-IP token-bucket rate limiter (Zero-Malloc, Zero-Wall-Clock) */
NODISCARD static bool consume_ip_rate_token(
    SwitchboardEngine_Owned *ctx,
    Ipv4BigEndian ip,
    MonotonicTimeUs now
) {
    const uint32_t base = hash_ipv4(ip) & ((uint32_t)UHURA_SB_RATE_BUCKETS - 1U);
    size_t target_idx   = (size_t)UHURA_SB_RATE_BUCKETS;
    size_t reclaim_idx  = (size_t)UHURA_SB_RATE_BUCKETS;

    for (uint32_t probe = 0U; probe < 4U; ++probe) {
        const size_t idx         = (size_t)((base + probe) & ((uint32_t)UHURA_SB_RATE_BUCKETS - 1U));
        const SbIpRateBucket *bk = &ctx->rate_buckets[idx];
        if (bk->occupied && (bk->ip.addr_be == ip.addr_be)) {
            target_idx = idx;
            break;
        }
        if (!bk->occupied && (reclaim_idx == (size_t)UHURA_SB_RATE_BUCKETS)) {
            reclaim_idx = idx;
        } else if (bk->occupied &&
                   (now.us > bk->last_update.us) &&
                   ((now.us - bk->last_update.us) > (uint64_t)BUCKET_STALE_IDLE_US) &&
                   (reclaim_idx == (size_t)UHURA_SB_RATE_BUCKETS)) {
            reclaim_idx = idx;
        }
    }

    if (target_idx == (size_t)UHURA_SB_RATE_BUCKETS) {
        if (reclaim_idx == (size_t)UHURA_SB_RATE_BUCKETS) {
            reclaim_idx = (size_t)base;
        }
        SbIpRateBucket *fresh = &ctx->rate_buckets[reclaim_idx];
        fresh->ip             = ip;
        fresh->tokens_q8      = (uint32_t)MAX_BURST_TOKENS_Q8 - (uint32_t)TOKENS_ONE_PKT_Q8;
        fresh->last_update    = now;
        fresh->occupied       = true;
        return true;
    }

    SbIpRateBucket *bk = &ctx->rate_buckets[target_idx];
    if (now.us > bk->last_update.us) {
        const uint64_t elapsed_us = now.us - bk->last_update.us;
        const uint64_t added_q8 =
            (elapsed_us * (uint64_t)UHURA_SB_REFILL_PKTS_PER_SEC * (uint64_t)TOKENS_ONE_PKT_Q8) /
            1000000ULL;
        const uint64_t sum = (uint64_t)bk->tokens_q8 + added_q8;
        bk->tokens_q8 = (sum > (uint64_t)MAX_BURST_TOKENS_Q8)
                        ? (uint32_t)MAX_BURST_TOKENS_Q8
                        : (uint32_t)sum;
        bk->last_update = now;
    }

    if (bk->tokens_q8 < (uint32_t)TOKENS_ONE_PKT_Q8) {
        return false;
    }

    bk->tokens_q8 -= (uint32_t)TOKENS_ONE_PKT_Q8;
    return true;
}

void SwitchboardEngine_init(SwitchboardEngine_Owned *ctx, SbServerSecret32 cookie_secret) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->cookie_secret  = cookie_secret;
    ctx->is_initialized = true;
}

void SwitchboardEngine_wipe(SwitchboardEngine_Owned *ctx) {
    assert(ctx != NULL);
    crypto_wipe(ctx, sizeof(*ctx));
}

void SwitchboardEngine_begin_reload(SwitchboardEngine_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_KRINGEN; ++i) {
        ctx->kringen[i].keep_on_reload = false;
    }
}

NODISCARD SbEngineError SwitchboardEngine_add_kring_by_key(
    SwitchboardEngine_Owned *ctx,
    SbAddKringKeyParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if ((params.auth_key == NULL) || !params.auth_key->is_valid) {
        return SB_ENG_ERR_INVALID_PARAMS;
    }

    /* 1. Preserve existing Kring + live peer table if auth_key already configured */
    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_KRINGEN; ++i) {
        SbKringSlot_Owned *kr = &ctx->kringen[i];
        if (kr->is_configured &&
            (crypto_verify32(kr->auth_key.auth_key, params.auth_key->auth_key) == 0)) {
            if ((params.label != NULL) && (params.label[0] != '\0')) {
                copy_label_bounded(kr->label, params.label);
            }
            kr->keep_on_reload = true;
            return SB_ENG_OK;
        }
    }

    /* 2. Allocate free Kring slot */
    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_KRINGEN; ++i) {
        SbKringSlot_Owned *kr = &ctx->kringen[i];
        if (!kr->is_configured) {
            memset(kr, 0, sizeof(*kr));
            copy_label_bounded(kr->label, (params.label != NULL) ? params.label : "kring");
            kr->auth_key       = *params.auth_key;
            kr->keep_on_reload = true;
            kr->is_configured  = true;
            return SB_ENG_OK;
        }
    }

    return SB_ENG_ERR_KRINGEN_FULL;
}

NODISCARD SbEngineError SwitchboardEngine_add_kring_by_name(
    SwitchboardEngine_Owned *ctx,
    SbAddKringNameParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    SbAuthKey_Owned derived = SbProto_derive_auth_key(params.kring_name);
    const SbEngineError err = SwitchboardEngine_add_kring_by_key(ctx, (SbAddKringKeyParams){
        .label    = params.label,
        .auth_key = &derived
    });
    SbAuthKey_wipe(&derived);
    return err;
}

void SwitchboardEngine_commit_reload(SwitchboardEngine_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_KRINGEN; ++i) {
        if (ctx->kringen[i].is_configured && !ctx->kringen[i].keep_on_reload) {
            crypto_wipe(&ctx->kringen[i], sizeof(ctx->kringen[i]));
        }
    }
}

void SwitchboardEngine_prune_expired(SwitchboardEngine_Owned *ctx, MonotonicTimeUs now) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_KRINGEN; ++i) {
        if (ctx->kringen[i].is_configured) {
            prune_kring_peers(&ctx->kringen[i], now);
        }
    }
}

static void upsert_verified_peer(
    SbKringSlot_Owned *kr,
    NodeId node_id,
    SbUdpEndpoint wan_endpoint,
    uint8_t socket_index,
    const SbNodeCard_Owned *card,
    MonotonicTimeUs now
) {
    size_t target_idx = (size_t)UHURA_SB_MAX_PEERS_PER_KRING;
    size_t oldest_idx = 0U;
    uint64_t oldest_t = UINT64_MAX;

    for (size_t i = 0U; i < (size_t)UHURA_SB_MAX_PEERS_PER_KRING; ++i) {
        const SbRegisteredPeer_Owned *p = &kr->peers[i];
        if (p->is_active && (p->node_id.val == node_id.val)) {
            target_idx = i;
            break;
        }
        if (!p->is_active && (target_idx == (size_t)UHURA_SB_MAX_PEERS_PER_KRING)) {
            target_idx = i;
        }
        if (p->is_active && (p->last_seen.us < oldest_t)) {
            oldest_t   = p->last_seen.us;
            oldest_idx = i;
        }
    }

    if (target_idx == (size_t)UHURA_SB_MAX_PEERS_PER_KRING) {
        target_idx = oldest_idx;
    }

    SbRegisteredPeer_Owned *slot = &kr->peers[target_idx];
    slot->node_id                = node_id;
    slot->wan_endpoint           = wan_endpoint;
    slot->socket_index           = socket_index;
    slot->card                   = *card;
    slot->last_seen              = now;
    slot->is_active              = true;
}

NODISCARD static bool try_handle_register_packet(
    SwitchboardEngine_Owned * restrict ctx,
    SbEnginePacketParams params,
    SbEngineAction_Owned * restrict out_action
) {
    if (params.raw_packet.len != (size_t)UHURA_SB_REGISTER_BYTES) {
        return false;
    }

    for (size_t k = 0U; k < (size_t)UHURA_SB_MAX_KRINGEN; ++k) {
        SbKringSlot_Owned *kr = &ctx->kringen[k];
        if (!kr->is_configured || !SbProto_matches_kring_tag(&kr->auth_key, params.raw_packet)) {
            continue;
        }

        SbRegisterParsed_Owned reg = {0};
        if (SbProto_open_register(&kr->auth_key, params.raw_packet, &reg) != SB_PROTO_OK) {
            continue;
        }

        prune_kring_peers(kr, params.now);

        /* Stateless endpoint cookie check BEFORE mutating table or sending peer list! */
        const SbCookie16 expected_cookie = SbProto_compute_stateless_cookie(
            ctx->cookie_secret,
            params.sender_wan,
            &kr->auth_key
        );

        const bool cookie_valid =
            reg.cookie_echo.has_cookie &&
            (crypto_verify16(reg.cookie_echo.bytes, expected_cookie.bytes) == 0);

        if (!cookie_valid) {
            if (SbProto_seal_challenge(&out_action->packet, (SbChallengeSealParams){
                    .sb_auth_key     = &kr->auth_key,
                    .outer_nonce     = params.reply_nonce,
                    .expected_cookie = expected_cookie
                }) == SB_PROTO_OK) {
                out_action->kind                = SB_ACTION_SEND_REPLY;
                out_action->target_wan          = params.sender_wan;
                out_action->egress_socket_index = params.arrival_socket_index;
                ctx->stat_cookie_challenges    += 1ULL;
                return true;
            }
            return false;
        }

        /* Cookie + AEAD verified: record peer WAN endpoint & build peer list */
        upsert_verified_peer(
            kr,
            reg.claimed_node_id,
            params.sender_wan,
            params.arrival_socket_index,
            &reg.card,
            params.now
        );

        SbPeerRecord_Owned peers_out[UHURA_SB_MAX_PEERS_IN_LIST];
        uint8_t out_count = 0U;
        for (size_t p = 0U;
             (p < (size_t)UHURA_SB_MAX_PEERS_PER_KRING) &&
             (out_count < (uint8_t)UHURA_SB_MAX_PEERS_IN_LIST);
             ++p) {
            const SbRegisteredPeer_Owned *peer = &kr->peers[p];
            if (!is_peer_fresh(peer, params.now) ||
                (peer->node_id.val == reg.claimed_node_id.val)) {
                continue;
            }
            peers_out[out_count].wan_endpoint = peer->wan_endpoint;
            peers_out[out_count].card         = peer->card;
            out_count = (uint8_t)(out_count + 1U);
        }

        if (SbProto_seal_peer_list(&out_action->packet, (SbPeerListSealParams){
                .sb_auth_key = &kr->auth_key,
                .outer_nonce = params.reply_nonce,
                .peers       = peers_out,
                .peer_count  = out_count
            }) == SB_PROTO_OK) {
            out_action->kind                = SB_ACTION_SEND_REPLY;
            out_action->target_wan          = params.sender_wan;
            out_action->egress_socket_index = params.arrival_socket_index;
            ctx->stat_registers_ok         += 1ULL;
            return true;
        }
        return false;
    }

    return false;
}

NODISCARD static bool try_handle_relay_packet(
    SwitchboardEngine_Owned * restrict ctx,
    SbEnginePacketParams params,
    SbEngineAction_Owned * restrict out_action
) {
    if ((params.raw_packet.len < (size_t)UHURA_SB_RELAY_MIN_BYTES) ||
        (params.raw_packet.len > (size_t)UHURA_SB_RELAY_MAX_BYTES)) {
        return false;
    }

    for (size_t k = 0U; k < (size_t)UHURA_SB_MAX_KRINGEN; ++k) {
        SbKringSlot_Owned *kr = &ctx->kringen[k];
        if (!kr->is_configured) {
            continue;
        }

        /* Fast sender membership gate: ONLY cookie-verified WAN endpoints may relay! */
        SbRegisteredPeer_Owned *sender_peer = NULL;
        for (size_t p = 0U; p < (size_t)UHURA_SB_MAX_PEERS_PER_KRING; ++p) {
            if (is_peer_fresh(&kr->peers[p], params.now) &&
                endpoints_equal(kr->peers[p].wan_endpoint, params.sender_wan)) {
                sender_peer = &kr->peers[p];
                break;
            }
        }
        if (sender_peer == NULL) {
            continue;
        }

        SbRelayUnwrapped_Loaned unwrapped = {0};
        if (SbProto_unwrap_relay(&kr->auth_key, params.raw_packet, &unwrapped) != SB_PROTO_OK) {
            continue;
        }

        /* Locate destination peer inside the SAME Kring */
        for (size_t p = 0U; p < (size_t)UHURA_SB_MAX_PEERS_PER_KRING; ++p) {
            const SbRegisteredPeer_Owned *dst = &kr->peers[p];
            if (!is_peer_fresh(dst, params.now) ||
                (dst->node_id.val != unwrapped.dest_node_id.val) ||
                (dst->node_id.val == sender_peer->node_id.val)) {
                continue;
            }

            sender_peer->last_seen = params.now;
            memcpy(
                out_action->packet.bytes,
                unwrapped.inner_v2_datagram.data,
                unwrapped.inner_v2_datagram.len
            );
            out_action->packet.len          = (uint16_t)unwrapped.inner_v2_datagram.len;
            out_action->packet.is_valid     = true;
            out_action->target_wan          = dst->wan_endpoint;
            out_action->egress_socket_index = dst->socket_index;
            out_action->kind                = SB_ACTION_FORWARD_DATAGRAM;
            ctx->stat_relays_forwarded     += 1ULL;
            return true;
        }
    }

    return false;
}

void SwitchboardEngine_handle_packet(
    SwitchboardEngine_Owned * restrict ctx,
    SbEnginePacketParams params,
    SbEngineAction_Owned * restrict out_action
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(out_action != NULL);
    *out_action = (SbEngineAction_Owned){0};
    out_action->kind = SB_ACTION_DROP;

    if ((params.raw_packet.data == NULL) ||
        (params.raw_packet.len == 0U) ||
        (params.sender_wan.ip.addr_be == 0U) ||
        (params.sender_wan.port.port == 0U)) {
        ctx->stat_dropped_unauth += 1ULL;
        return;
    }

    /* 1. Per-IP Token-Bucket Rate Gate */
    if (!consume_ip_rate_token(ctx, params.sender_wan.ip, params.now)) {
        ctx->stat_dropped_rate_limit += 1ULL;
        return;
    }

    /* 2. Authenticated Registration / Cookie Challenge */
    if (try_handle_register_packet(ctx, params, out_action)) {
        return;
    }

    /* 3. Authenticated Blind Relay */
    if (try_handle_relay_packet(ctx, params, out_action)) {
        return;
    }

    ctx->stat_dropped_unauth += 1ULL;
}
