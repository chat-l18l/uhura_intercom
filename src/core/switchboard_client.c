#include "core/switchboard_client.h"

#include "monocypher.h"

#include <string.h>

static void copy_name_safe(char dst[UHURA_STATION_NAME_MAX], const char *src) {
    memset(dst, 0, (size_t)UHURA_STATION_NAME_MAX);
    if (src == NULL) {
        return;
    }
    for (size_t i = 0U; i < ((size_t)UHURA_STATION_NAME_MAX - 1U); ++i) {
        if (src[i] == '\0') {
            break;
        }
        dst[i] = src[i];
    }
}

NODISCARD static bool sb_endpoints_equal(SbUdpEndpoint a, SbUdpEndpoint b) {
    return (a.ip.addr_be == b.ip.addr_be) && (a.port.port == b.port.port);
}

NODISCARD static bool is_configured_server_endpoint(
    const SwitchboardClient_Owned *ctx,
    SbUdpEndpoint ep,
    uint8_t *out_srv_idx
) {
    for (uint8_t i = 0U; i < ctx->server_count; ++i) {
        if (ctx->servers[i].is_configured && sb_endpoints_equal(ctx->servers[i].endpoint, ep)) {
            if (out_srv_idx != NULL) {
                *out_srv_idx = i;
            }
            return true;
        }
    }
    return false;
}

static void ctrl_outbox_push_move(
    SbClientOutbox_Owned * restrict box,
    SbUdpEndpoint dst,
    SbWirePacket_Owned * restrict pkt
) {
    assert(box != NULL);
    assert(pkt != NULL);
    assert(pkt->is_valid);

    if (box->count >= (uint8_t)UHURA_SB_CLIENT_OUTBOX_CAP) {
        box->items[box->tail] = (SbClientTxDatagram_Owned){0};
        box->tail  = (uint8_t)((box->tail + 1U) % (uint8_t)UHURA_SB_CLIENT_OUTBOX_CAP);
        box->count = (uint8_t)(box->count - 1U);
    }

    SbClientTxDatagram_Owned *slot = &box->items[box->head];
    slot->destination = dst;
    SbWirePacket_move(&slot->packet, pkt);
    slot->is_valid = true;

    box->head  = (uint8_t)((box->head + 1U) % (uint8_t)UHURA_SB_CLIENT_OUTBOX_CAP);
    box->count = (uint8_t)(box->count + 1U);
}

static void enqueue_register_for_kring(
    SwitchboardClient_Owned *ctx,
    uint8_t kring_idx,
    uint8_t srv_idx,
    SbClientNoncePair nonces
) {
    assert(ctx != NULL);
    if ((kring_idx >= ctx->kring_count) || (srv_idx >= ctx->server_count)) {
        return;
    }

    const SbClientKring_Owned *kr = &ctx->kringen[kring_idx];
    const SbServerSlot *srv       = &ctx->servers[srv_idx];
    if (!kr->is_configured || !srv->is_configured) {
        return;
    }

    /* Perturb nonce per kring_idx so multi-kring bursts never reuse an outer/card nonce */
    RandomNonce24 c_nonce = nonces.card_nonce;
    RandomNonce24 o_nonce = nonces.outer_nonce;
    c_nonce.bytes[0] ^= (uint8_t)(kring_idx * 0x37U + 0x11U);
    o_nonce.bytes[0] ^= (uint8_t)(kring_idx * 0x5DU + 0x22U);

    SbNodeCard_Owned self_card = {0};
    if (SbNodeCard_seal(&self_card, (SbNodeCardSealParams){
            .kring_key      = &kr->e2e_key,
            .nonce          = c_nonce,
            .sender_node_id = ctx->local_node_id,
            .sender_pubkey  = ctx->local_pubkey,
            .boot_salt      = ctx->local_boot_salt,
            .lan_endpoint   = ctx->local_lan_hint,
            .station_name   = ctx->station_name
        }) != SB_PROTO_OK) {
        return;
    }

    SbWirePacket_Owned reg_pkt = {0};
    if (SbProto_seal_register(&reg_pkt, ctx->local_node_id, (SbRegisterSealParams){
            .sb_auth_key = &kr->sb_auth_key,
            .outer_nonce = o_nonce,
            .cookie_echo = kr->cookies[srv_idx],
            .self_card   = &self_card
        }) == SB_PROTO_OK) {
        ctrl_outbox_push_move(&ctx->ctrl_outbox, srv->endpoint, &reg_pkt);
    }
}

void SwitchboardClient_init(SwitchboardClient_Owned *ctx, SbClientInitParams params) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));

    ctx->local_node_id             = params.local_node_id;
    ctx->local_pubkey              = params.local_pubkey;
    ctx->local_boot_salt           = params.local_boot_salt;
    ctx->local_lan_hint            = params.local_lan_hint;
    ctx->immediate_register_needed = true;
    copy_name_safe(ctx->station_name, params.station_name);
    ctx->is_initialized = true;
}

void SwitchboardClient_wipe(SwitchboardClient_Owned *ctx) {
    assert(ctx != NULL);
    crypto_wipe(ctx, sizeof(*ctx));
}

NODISCARD static bool is_ipv4_loopback(Ipv4BigEndian ip) {
    return ((ip.addr_be >> 24U) & 0xFFU) == 127U;
}

NODISCARD SbClientError SwitchboardClient_add_server(
    SwitchboardClient_Owned *ctx,
    SbUdpEndpoint server_endpoint
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if ((server_endpoint.ip.addr_be == 0U) || (server_endpoint.port.port == 0U)) {
        return SB_CLI_ERR_INVALID_PARAMS;
    }

    /* Prevent self-loop where a client points --server at its own local UDP port */
    if ((ctx->local_lan_hint.port.port != 0U) &&
        (server_endpoint.port.port == ctx->local_lan_hint.port.port)) {
        if (is_ipv4_loopback(server_endpoint.ip) ||
            ((ctx->local_lan_hint.ip.addr_be != 0U) &&
             (server_endpoint.ip.addr_be == ctx->local_lan_hint.ip.addr_be))) {
            return SB_CLI_ERR_SELF_ENDPOINT;
        }
    }

    for (uint8_t i = 0U; i < ctx->server_count; ++i) {
        if (sb_endpoints_equal(ctx->servers[i].endpoint, server_endpoint)) {
            return SB_CLI_OK;
        }
    }
    if (ctx->server_count >= (uint8_t)UHURA_SB_MAX_SERVERS) {
        return SB_CLI_ERR_SERVERS_FULL;
    }

    ctx->servers[ctx->server_count].endpoint      = server_endpoint;
    ctx->servers[ctx->server_count].is_configured = true;
    ctx->server_count = (uint8_t)(ctx->server_count + 1U);
    ctx->immediate_register_needed = true;
    return SB_CLI_OK;
}

NODISCARD SbClientError SwitchboardClient_add_kring(
    SwitchboardClient_Owned *ctx,
    ByteSlice_Loaned kring_name
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if (ctx->kring_count >= (uint8_t)UHURA_MAX_KRINGEN) {
        return SB_CLI_ERR_KRINGEN_FULL;
    }

    KringKey_Owned e2e   = KringKey_derive(kring_name);
    SbAuthKey_Owned auth = SbProto_derive_auth_key(kring_name);

    for (uint8_t i = 0U; i < ctx->kring_count; ++i) {
        if (crypto_verify32(ctx->kringen[i].sb_auth_key.auth_key, auth.auth_key) == 0) {
            KringKey_wipe(&e2e);
            SbAuthKey_wipe(&auth);
            return SB_CLI_OK;
        }
    }

    SbClientKring_Owned *slot = &ctx->kringen[ctx->kring_count];
    memset(slot, 0, sizeof(*slot));
    slot->e2e_key       = e2e;
    slot->sb_auth_key   = auth;
    slot->is_configured = true;
    ctx->kring_count    = (uint8_t)(ctx->kring_count + 1U);

    KringKey_wipe(&e2e);
    SbAuthKey_wipe(&auth);
    ctx->immediate_register_needed = true;
    return SB_CLI_OK;
}

NODISCARD bool SwitchboardClient_has_servers(const SwitchboardClient_Owned *ctx) {
    assert(ctx != NULL);
    return (ctx->server_count > 0U);
}

NODISCARD SbUplinkState SwitchboardClient_uplink_state(
    const SwitchboardClient_Owned *ctx,
    MonotonicTimeUs now
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if (ctx->server_count == 0U) {
        return SB_UPLINK_DISABLED;
    }

    const SbServerSlot *srv = &ctx->servers[ctx->active_server_idx];
    if (!srv->is_configured || !srv->ever_registered) {
        return SB_UPLINK_CONNECTING;
    }

    const uint64_t age_us =
        (now.us >= srv->last_registered_rx.us) ? (now.us - srv->last_registered_rx.us) : 0ULL;
    if (age_us <= (uint64_t)UHURA_SB_PEER_EXPIRY_US) {
        return SB_UPLINK_ONLINE;
    }
    return SB_UPLINK_CONNECTING;
}

void SwitchboardClient_note_lan_peer(
    SwitchboardClient_Owned *ctx,
    SbClientLanNoteParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if (!StationId_is_valid(params.slot) || (params.lan_endpoint.ip.addr_be == 0U)) {
        return;
    }

    SbPeerRoute *rt   = &ctx->routes[params.slot.id - 1U];
    rt->peer_node_id  = params.peer_node_id;
    rt->lan_endpoint  = params.lan_endpoint;
    rt->last_lan_seen = params.now;
    rt->has_lan       = true;
    rt->is_bound      = true;
}

void SwitchboardClient_tick(
    SwitchboardClient_Owned *ctx,
    SbClientTickParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if ((ctx->server_count == 0U) || (ctx->kring_count == 0U)) {
        return;
    }

    const SbServerSlot *active_srv = &ctx->servers[ctx->active_server_idx];

    /* Dual-VPS Failover: if active VPS stopped replying for > 18s after a send, switch! */
    if ((ctx->server_count > 1U) && ctx->awaiting_server_reply) {
        const uint64_t since_tx = (params.now.us >= ctx->last_register_tx.us)
                                  ? (params.now.us - ctx->last_register_tx.us)
                                  : 0ULL;
        const uint64_t since_rx = (params.now.us >= active_srv->last_rx.us)
                                  ? (params.now.us - active_srv->last_rx.us)
                                  : 0ULL;

        if ((since_tx >= (uint64_t)UHURA_SB_RETRY_REGISTER_US) &&
            (!active_srv->ever_replied || (since_rx >= (uint64_t)UHURA_SB_FAILOVER_TIMEOUT_US))) {
            ctx->active_server_idx         = (uint8_t)((ctx->active_server_idx + 1U) % ctx->server_count);
            ctx->immediate_register_needed = true;
        }
    }

    const uint64_t elapsed_since_tx = (params.now.us >= ctx->last_register_tx.us)
                                      ? (params.now.us - ctx->last_register_tx.us)
                                      : 0ULL;

    const bool retry_unanswered =
        ctx->awaiting_server_reply &&
        (elapsed_since_tx >= (uint64_t)UHURA_SB_RETRY_REGISTER_US);
    const bool keepalive_due =
        (elapsed_since_tx >= (uint64_t)UHURA_SB_REGISTER_INTERVAL_US);

    if (ctx->immediate_register_needed || retry_unanswered || keepalive_due) {
        ctx->immediate_register_needed = false;
        ctx->awaiting_server_reply     = true;
        ctx->last_register_tx          = params.now;

        for (uint8_t k = 0U; k < ctx->kring_count; ++k) {
            enqueue_register_for_kring(ctx, k, ctx->active_server_idx, params.nonces);
        }
    }
}

NODISCARD bool SwitchboardClient_try_consume_control_rx(
    SwitchboardClient_Owned * restrict ctx,
    IntercomCore_Owned * restrict core,
    SbClientRxParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(core != NULL);

    if (ctx->server_count == 0U) {
        return false;
    }

    uint8_t srv_idx = 0U;
    if (!is_configured_server_endpoint(ctx, params.source_endpoint, &srv_idx)) {
        return false;
    }

    for (uint8_t k = 0U; k < ctx->kring_count; ++k) {
        SbClientKring_Owned *kr = &ctx->kringen[k];
        if (!kr->is_configured ||
            !SbProto_matches_kring_tag(&kr->sb_auth_key, params.raw_datagram)) {
            continue;
        }

        SbServerReply_Owned reply = {0};
        if (SbProto_open_server_reply(&kr->sb_auth_key, params.raw_datagram, &reply) !=
            SB_PROTO_OK) {
            continue;
        }

        ctx->servers[srv_idx].last_rx      = params.now;
        ctx->servers[srv_idx].ever_replied = true;
        ctx->awaiting_server_reply         = false;

        if (reply.kind == SB_PKT_COOKIE_CHALLENGE) {
            /* Cache stateless cookie & immediately send authenticated echo */
            kr->cookies[srv_idx] = reply.challenge_cookie;
            enqueue_register_for_kring(ctx, k, srv_idx, params.reply_nonces);
            return true;
        }

        if (reply.kind == SB_PKT_PEER_LIST) {
            ctx->servers[srv_idx].last_registered_rx = params.now;
            ctx->servers[srv_idx].ever_registered    = true;

            for (uint8_t p = 0U; p < reply.peer_count; ++p) {
                SbNodeCardInfo card_info = {0};
                if (SbNodeCard_open(
                        &kr->e2e_key,
                        &reply.peers[p].card,
                        &card_info
                    ) != SB_PROTO_OK) {
                    continue;
                }
                if (card_info.node_id.val == ctx->local_node_id.val) {
                    continue;
                }

                StationId slot = { .id = 0U };
                if (IntercomCore_upsert_discovered_peer(
                        core,
                        (DiscoveredPeerParams){
                            .peer_node_id   = card_info.node_id,
                            .peer_pubkey    = card_info.pubkey,
                            .peer_boot_salt = card_info.boot_salt,
                            .station_name   = card_info.station_name,
                            .now            = params.now
                        },
                        &slot
                    ) != CORE_OK) {
                    continue;
                }

                SbPeerRoute *rt  = &ctx->routes[slot.id - 1U];
                rt->peer_node_id = card_info.node_id;
                rt->kring_index  = k;
                rt->wan_endpoint = reply.peers[p].wan_endpoint;
                rt->has_wan      = (reply.peers[p].wan_endpoint.ip.addr_be != 0U) &&
                                   (reply.peers[p].wan_endpoint.port.port != 0U);
                rt->is_bound     = true;

                /* Force immediate heartbeat from IntercomCore to punch Direct WAN NAT hole! */
                if ((rt->last_direct_wan_rx.us == 0ULL) && rt->has_wan) {
                    core->last_heartbeat_tx = (MonotonicTimeUs){ .us = 0ULL };
                }
            }
            return true;
        }
    }

    return false;
}

void SwitchboardClient_note_verified_v2_rx(
    SwitchboardClient_Owned *ctx,
    SbClientVerifiedRxParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if (!StationId_is_valid(params.slot) || (params.source_endpoint.ip.addr_be == 0U)) {
        return;
    }

    /* If packet arrived via the Switchboard relay IP:port, do NOT treat as Direct P2P! */
    if (is_configured_server_endpoint(ctx, params.source_endpoint, NULL)) {
        return;
    }

    SbPeerRoute *rt = &ctx->routes[params.slot.id - 1U];
    if (!rt->is_bound) {
        return;
    }

    /* If it came from the peer's known LAN IP, refresh LAN timer */
    if (rt->has_lan && (rt->lan_endpoint.ip.addr_be == params.source_endpoint.ip.addr_be)) {
        rt->lan_endpoint  = params.source_endpoint;
        rt->last_lan_seen = params.now;
        return;
    }

    /* Authenticated Direct WAN / Hole-Punch / Roaming! */
    rt->wan_endpoint       = params.source_endpoint;
    rt->last_direct_wan_rx = params.now;
    rt->has_wan            = true;
}

NODISCARD SbClientError SwitchboardClient_pop_ctrl_tx_move(
    SwitchboardClient_Owned * restrict ctx,
    SbClientTxDatagram_Owned * restrict out_tx
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(out_tx != NULL);

    *out_tx = (SbClientTxDatagram_Owned){0};
    if (ctx->ctrl_outbox.count == 0U) {
        return SB_CLI_ERR_OUTBOX_EMPTY;
    }

    SbClientTxDatagram_Owned *slot = &ctx->ctrl_outbox.items[ctx->ctrl_outbox.tail];
    assert(slot->is_valid);

    out_tx->destination = slot->destination;
    SbWirePacket_move(&out_tx->packet, &slot->packet);
    out_tx->is_valid = true;
    *slot            = (SbClientTxDatagram_Owned){0};

    ctx->ctrl_outbox.tail =
        (uint8_t)((ctx->ctrl_outbox.tail + 1U) % (uint8_t)UHURA_SB_CLIENT_OUTBOX_CAP);
    ctx->ctrl_outbox.count = (uint8_t)(ctx->ctrl_outbox.count - 1U);
    return SB_CLI_OK;
}

NODISCARD SbPeerPathKind SwitchboardClient_active_path(
    const SwitchboardClient_Owned *ctx,
    StationId slot,
    MonotonicTimeUs now
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);

    if (!StationId_is_valid(slot)) {
        return SB_PATH_NONE;
    }

    const SbPeerRoute *rt = &ctx->routes[slot.id - 1U];
    if (!rt->is_bound) {
        return SB_PATH_NONE;
    }

    /* Tier 1: Direct Off-Grid LAN */
    if (rt->has_lan && (rt->last_lan_seen.us > 0ULL)) {
        const uint64_t age_lan =
            (now.us >= rt->last_lan_seen.us) ? (now.us - rt->last_lan_seen.us) : 0ULL;
        if (age_lan <= (uint64_t)UHURA_SB_DIRECT_LAN_TTL_US) {
            return SB_PATH_DIRECT_LAN;
        }
    }

    /* Tier 2: Direct WAN (Simultaneous UDP Hole-Punch verified!) */
    if (rt->has_wan && (rt->last_direct_wan_rx.us > 0ULL)) {
        const uint64_t age_wan =
            (now.us >= rt->last_direct_wan_rx.us) ? (now.us - rt->last_direct_wan_rx.us) : 0ULL;
        if (age_wan <= (uint64_t)UHURA_SB_DIRECT_WAN_TTL_US) {
            return SB_PATH_DIRECT_WAN;
        }
    }

    /* Tier 3: Blind Amsterdam Switchboard Relay */
    if ((ctx->server_count > 0U) && (rt->kring_index < ctx->kring_count)) {
        return SB_PATH_RELAY_WAN;
    }

    if (rt->has_lan) {
        return SB_PATH_DIRECT_LAN;
    }
    return SB_PATH_NONE;
}

NODISCARD SbClientError SwitchboardClient_route_v2_tx(
    const SwitchboardClient_Owned * restrict ctx,
    SbClientRouteTxParams params,
    SbClientRoutedPacket_Owned * restrict out_routed
) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert(out_routed != NULL);

    *out_routed = (SbClientRoutedPacket_Owned){0};
    if (!StationId_is_valid(params.recipient_slot) ||
        (params.v2_datagram.data == NULL) ||
        (params.v2_datagram.len < (size_t)UHURA_WIRE_V2_MIN_BYTES) ||
        (params.v2_datagram.len > (size_t)UHURA_WIRE_V2_MAX_BYTES)) {
        return SB_CLI_ERR_INVALID_PARAMS;
    }

    const SbPeerRoute *rt = &ctx->routes[params.recipient_slot.id - 1U];
    if (!rt->is_bound) {
        return SB_CLI_ERR_NO_ROUTE;
    }

    const SbPeerPathKind tier = SwitchboardClient_active_path(ctx, params.recipient_slot, params.now);

    /* Tier 1: Direct LAN */
    if (tier == SB_PATH_DIRECT_LAN) {
        out_routed->chosen_path        = SB_PATH_DIRECT_LAN;
        out_routed->destination        = rt->lan_endpoint;
        memcpy(out_routed->wire_packet.bytes, params.v2_datagram.data, params.v2_datagram.len);
        out_routed->wire_packet.len      = (uint16_t)params.v2_datagram.len;
        out_routed->wire_packet.is_valid = true;
        return SB_CLI_OK;
    }

    /* Tier 2: Direct WAN (or hole-punch HEARTBEAT probe when WAN endpoint is known!) */
    if ((tier == SB_PATH_DIRECT_WAN) ||
        ((tier == SB_PATH_RELAY_WAN) &&
         (params.packet_kind == PACKET_KIND_HEARTBEAT) &&
         rt->has_wan)) {
        out_routed->chosen_path        = SB_PATH_DIRECT_WAN;
        out_routed->destination        = rt->wan_endpoint;
        memcpy(out_routed->wire_packet.bytes, params.v2_datagram.data, params.v2_datagram.len);
        out_routed->wire_packet.len      = (uint16_t)params.v2_datagram.len;
        out_routed->wire_packet.is_valid = true;
        return SB_CLI_OK;
    }

    /* Tier 3: Blind 16B Relay via active Amsterdam Switchboard */
    if (tier == SB_PATH_RELAY_WAN) {
        const SbClientKring_Owned *kr = &ctx->kringen[rt->kring_index];
        const SbServerSlot *srv       = &ctx->servers[ctx->active_server_idx];
        if (!kr->is_configured || !srv->is_configured) {
            return SB_CLI_ERR_NO_ROUTE;
        }

        if (SbProto_wrap_relay(&out_routed->wire_packet, (SbRelayWrapParams){
                .sb_auth_key       = &kr->sb_auth_key,
                .dest_node_id      = rt->peer_node_id,
                .inner_v2_datagram = params.v2_datagram
            }) != SB_PROTO_OK) {
            return SB_CLI_ERR_NO_ROUTE;
        }

        out_routed->chosen_path = SB_PATH_RELAY_WAN;
        out_routed->destination = srv->endpoint;
        return SB_CLI_OK;
    }

    return SB_CLI_ERR_NO_ROUTE;
}
