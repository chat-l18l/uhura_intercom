#include "platform/win32_hal.h"

#include <iphlpapi.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static bool parse_win_sockaddr(
    const char *ip_str,
    UdpPort port,
    struct sockaddr_storage *out_storage,
    int *out_len
) {
    assert(out_storage != NULL);
    assert(out_len != NULL);
    memset(out_storage, 0, sizeof(*out_storage));

    const char *effective_ip =
        ((ip_str == NULL) || (ip_str[0] == '\0')) ? "0.0.0.0" : ip_str;

    struct sockaddr_in *sin4 = (struct sockaddr_in *)out_storage;
    if (InetPtonA(AF_INET, effective_ip, &sin4->sin_addr) == 1) {
        sin4->sin_family = AF_INET;
        sin4->sin_port   = htons(port.port);
        *out_len         = (int)sizeof(struct sockaddr_in);
        return true;
    }

    struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)out_storage;
    if (InetPtonA(AF_INET6, effective_ip, &sin6->sin6_addr) == 1) {
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port   = htons(port.port);
        *out_len          = (int)sizeof(struct sockaddr_in6);
        return true;
    }

    return false;
}

static bool win_sockaddr_matches_endpoint(
    const struct sockaddr_storage *a,
    int a_len,
    const WinUdpEndpoint *ep
) {
    if (!ep->is_configured ||
        (a->ss_family != ep->addr.ss_family) ||
        (a_len < ep->addr_len)) {
        return false;
    }
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *sa = (const struct sockaddr_in *)a;
        const struct sockaddr_in *sb = (const struct sockaddr_in *)&ep->addr;
        return (sa->sin_addr.s_addr == sb->sin_addr.s_addr) &&
               (sa->sin_port == sb->sin_port);
    }
    if (a->ss_family == AF_INET6) {
        const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)a;
        const struct sockaddr_in6 *sb6 = (const struct sockaddr_in6 *)&ep->addr;
        return (sa6->sin6_port == sb6->sin6_port) &&
               (memcmp(&sa6->sin6_addr, &sb6->sin6_addr, sizeof(struct in6_addr)) == 0);
    }
    return false;
}

NODISCARD WinHalError WinUdpTransport_open(
    WinUdpTransport_Owned *ctx,
    WinUdpBindParams params
) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->sock.handle = INVALID_SOCKET;

    if (WSAStartup(MAKEWORD(2, 2), &ctx->wsa_data) != 0) {
        return WIN_HAL_ERR_WSA_INIT;
    }
    ctx->wsa_started = true;

    struct sockaddr_storage bind_addr;
    int bind_len = 0;
    if (!parse_win_sockaddr(params.bind_ip, params.bind_port, &bind_addr, &bind_len)) {
        WSACleanup();
        ctx->wsa_started = false;
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    const SOCKET s = socket((int)bind_addr.ss_family, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        ctx->wsa_started = false;
        return WIN_HAL_ERR_SOCKET_OPEN;
    }

    u_long nonblocking = 1UL;
    (void)ioctlsocket(s, (long)FIONBIO, &nonblocking);

    /* Enforce exclusive unicast UDP port ownership (prevents silent port hijacking) */
#ifdef SO_EXCLUSIVEADDRUSE
    const char excl = 1;
    (void)setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, &excl, (int)sizeof(excl));
#endif

    if (bind(s, (const struct sockaddr *)&bind_addr, bind_len) == SOCKET_ERROR) {
        (void)closesocket(s);
        WSACleanup();
        ctx->wsa_started = false;
        return WIN_HAL_ERR_SOCKET_BIND;
    }

    ctx->sock.handle = s;
    ctx->family      = (ADDRESS_FAMILY)bind_addr.ss_family;
    ctx->is_open     = true;
    return WIN_HAL_OK;
}

void WinUdpTransport_close(WinUdpTransport_Owned *ctx) {
    assert(ctx != NULL);
    if (ctx->sock.handle != INVALID_SOCKET) {
        (void)closesocket(ctx->sock.handle);
        ctx->sock.handle = INVALID_SOCKET;
    }
    if (ctx->wsa_started) {
        WSACleanup();
        ctx->wsa_started = false;
    }
    ctx->is_open = false;
}

NODISCARD WinHalError WinUdpTransport_set_peer_endpoint(
    WinUdpTransport_Owned *ctx,
    WinUdpPeerParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_open);

    if (!StationId_is_valid(params.station) ||
        (params.ip_str == NULL) ||
        (params.port.port == 0U)) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    struct sockaddr_storage peer_addr;
    int peer_len = 0;
    if (!parse_win_sockaddr(params.ip_str, params.port, &peer_addr, &peer_len)) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }
    if ((ADDRESS_FAMILY)peer_addr.ss_family != ctx->family) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    const size_t idx = (size_t)(params.station.id - 1U);
    ctx->peer_endpoints[idx].addr          = peer_addr;
    ctx->peer_endpoints[idx].addr_len      = peer_len;
    ctx->peer_endpoints[idx].is_configured = true;
    return WIN_HAL_OK;
}

NODISCARD WinHalError WinUdpTransport_set_peer_ipv4(
    WinUdpTransport_Owned *ctx,
    WinUdpPeerIpv4Params params
) {
    assert(ctx != NULL);
    assert(ctx->is_open);

    if (!StationId_is_valid(params.station) ||
        (params.port.port == 0U) ||
        (ctx->family != AF_INET)) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    const size_t idx = (size_t)(params.station.id - 1U);
    memset(&ctx->peer_endpoints[idx].addr, 0, sizeof(ctx->peer_endpoints[idx].addr));

    struct sockaddr_in *sin4 = (struct sockaddr_in *)&ctx->peer_endpoints[idx].addr;
    sin4->sin_family = AF_INET;
    sin4->sin_addr   = params.ipv4_addr;
    sin4->sin_port   = htons(params.port.port);

    ctx->peer_endpoints[idx].addr_len      = (int)sizeof(struct sockaddr_in);
    ctx->peer_endpoints[idx].is_configured = true;
    return WIN_HAL_OK;
}

NODISCARD WinHalError WinUdpTransport_send_fanout(
    const WinUdpTransport_Owned *ctx,
    WinUdpFanoutParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_open);
    assert(params.datagram.data != NULL);
    assert(params.datagram.len > 0U);

    WinHalError status = WIN_HAL_OK;

    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        const StationId st = { .id = id };
        if (!TargetPeerMask_contains(params.recipients, st)) {
            continue;
        }

        const WinUdpEndpoint *ep = &ctx->peer_endpoints[id - 1U];
        if (!ep->is_configured) {
            continue;
        }

        const int sent = sendto(
            ctx->sock.handle,
            (const char *)params.datagram.data,
            (int)params.datagram.len,
            0,
            (const struct sockaddr *)&ep->addr,
            ep->addr_len
        );
        if (sent == SOCKET_ERROR) {
            status = WIN_HAL_ERR_SEND_FAILED;
        }
    }

    return status;
}

NODISCARD WinHalError WinUdpTransport_recv_next(
    const WinUdpTransport_Owned *ctx,
    WireDatagram_Owned *out_dgram,
    StationId *out_hinted_sender
) {
    assert(ctx != NULL);
    assert(ctx->is_open);
    assert(out_dgram != NULL);

    *out_dgram = (WireDatagram_Owned){0};
    if (out_hinted_sender != NULL) {
        *out_hinted_sender = (StationId){ .id = 0U };
    }

    struct sockaddr_storage src_addr;
    int src_len = (int)sizeof(src_addr);
    memset(&src_addr, 0, sizeof(src_addr));

    char scratch[UHURA_MAX_WIRE_BYTES + 16U];
    const int nread = recvfrom(
        ctx->sock.handle,
        scratch,
        (int)sizeof(scratch),
        0,
        (struct sockaddr *)&src_addr,
        &src_len
    );

    if (nread == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) {
            return WIN_HAL_ERR_WOULD_BLOCK;
        }
        return WIN_HAL_ERR_RECV_FAILED;
    }

    if ((nread < (int)UHURA_WIRE_HEADER_BYTES) ||
        (nread > (int)UHURA_MAX_WIRE_BYTES)) {
        return WIN_HAL_ERR_RECV_FAILED;
    }

    if (out_hinted_sender != NULL) {
        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            if (win_sockaddr_matches_endpoint(&src_addr, src_len, &ctx->peer_endpoints[id - 1U])) {
                *out_hinted_sender = (StationId){ .id = id };
                break;
            }
        }
    }

    memcpy(out_dgram->bytes, scratch, (size_t)nread);
    out_dgram->len      = (uint16_t)nread;
    out_dgram->is_valid = true;
    return WIN_HAL_OK;
}

NODISCARD WinHalError WinUdpTransport_resolve_server_spec(
    const char *host_port_spec,
    SbUdpEndpoint *out_endpoint
) {
    assert(out_endpoint != NULL);
    *out_endpoint = (SbUdpEndpoint){0};

    if ((host_port_spec == NULL) || (host_port_spec[0] == '\0')) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    char host_buf[128];
    memset(host_buf, 0, sizeof(host_buf));
    uint16_t port_num = (uint16_t)UHURA_SB_DEFAULT_PORT;

    const char *colon = strrchr(host_port_spec, ':');
    if (colon != NULL) {
        const size_t hlen = (size_t)(colon - host_port_spec);
        if ((hlen == 0U) || (hlen >= sizeof(host_buf))) {
            return WIN_HAL_ERR_INVALID_ADDRESS;
        }
        memcpy(host_buf, host_port_spec, hlen);
        char *endp = NULL;
        const unsigned long pv = strtoul(colon + 1, &endp, 10);
        if ((endp == (colon + 1)) || (*endp != '\0') || (pv == 0UL) || (pv > 65535UL)) {
            return WIN_HAL_ERR_INVALID_ADDRESS;
        }
        port_num = (uint16_t)pv;
    } else {
        const size_t hlen = strlen(host_port_spec);
        if (hlen >= sizeof(host_buf)) {
            return WIN_HAL_ERR_INVALID_ADDRESS;
        }
        memcpy(host_buf, host_port_spec, hlen);
    }

    struct in_addr addr4;
    if (InetPtonA(AF_INET, host_buf, &addr4) == 1) {
        out_endpoint->ip.addr_be = ntohl(addr4.s_addr);
        out_endpoint->port.port  = port_num;
        return WIN_HAL_OK;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo *res = NULL;
    if ((getaddrinfo(host_buf, NULL, &hints, &res) != 0) || (res == NULL)) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    const struct sockaddr_in *sin4 = (const struct sockaddr_in *)res->ai_addr;
    out_endpoint->ip.addr_be       = ntohl(sin4->sin_addr.s_addr);
    out_endpoint->port.port        = port_num;
    freeaddrinfo(res);
    return (out_endpoint->ip.addr_be != 0U) ? WIN_HAL_OK : WIN_HAL_ERR_INVALID_ADDRESS;
}

NODISCARD WinHalError WinUdpTransport_send_to_endpoint(
    const WinUdpTransport_Owned *ctx,
    SbUdpEndpoint destination,
    ByteSlice_Loaned datagram
) {
    assert(ctx != NULL);
    assert(ctx->is_open);

    if ((destination.ip.addr_be == 0U) ||
        (destination.port.port == 0U) ||
        (datagram.data == NULL) ||
        (datagram.len == 0U)) {
        return WIN_HAL_ERR_INVALID_ADDRESS;
    }

    struct sockaddr_in dst_sin;
    memset(&dst_sin, 0, sizeof(dst_sin));
    dst_sin.sin_family      = AF_INET;
    dst_sin.sin_addr.s_addr = htonl(destination.ip.addr_be);
    dst_sin.sin_port        = htons(destination.port.port);

    const int sent = sendto(
        ctx->sock.handle,
        (const char *)datagram.data,
        (int)datagram.len,
        0,
        (const struct sockaddr *)&dst_sin,
        (int)sizeof(dst_sin)
    );
    return (sent != SOCKET_ERROR) ? WIN_HAL_OK : WIN_HAL_ERR_SEND_FAILED;
}

NODISCARD WinHalError WinUdpTransport_recv_any(
    const WinUdpTransport_Owned *ctx,
    SbWirePacket_Owned *out_pkt,
    SbUdpEndpoint *out_source,
    StationId *out_hinted_sender
) {
    assert(ctx != NULL);
    assert(ctx->is_open);
    assert(out_pkt != NULL);
    assert(out_source != NULL);

    *out_pkt    = (SbWirePacket_Owned){0};
    *out_source = (SbUdpEndpoint){0};
    if (out_hinted_sender != NULL) {
        *out_hinted_sender = (StationId){ .id = 0U };
    }

    struct sockaddr_storage src_addr;
    int src_len = (int)sizeof(src_addr);
    memset(&src_addr, 0, sizeof(src_addr));

    const int nread = recvfrom(
        ctx->sock.handle,
        (char *)out_pkt->bytes,
        (int)sizeof(out_pkt->bytes),
        0,
        (struct sockaddr *)&src_addr,
        &src_len
    );
    if (nread == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) {
            return WIN_HAL_ERR_WOULD_BLOCK;
        }
        return WIN_HAL_ERR_RECV_FAILED;
    }
    if ((nread < (int)UHURA_WIRE_HEADER_BYTES) ||
        (nread > (int)UHURA_SB_MAX_PACKET_BYTES)) {
        return WIN_HAL_ERR_RECV_FAILED;
    }

    if (src_addr.ss_family == AF_INET) {
        const struct sockaddr_in *sin4 = (const struct sockaddr_in *)&src_addr;
        out_source->ip.addr_be         = ntohl(sin4->sin_addr.s_addr);
        out_source->port.port          = ntohs(sin4->sin_port);
    }

    if (out_hinted_sender != NULL) {
        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            if (win_sockaddr_matches_endpoint(&src_addr, src_len, &ctx->peer_endpoints[id - 1U])) {
                *out_hinted_sender = (StationId){ .id = id };
                break;
            }
        }
    }

    out_pkt->len      = (uint16_t)nread;
    out_pkt->is_valid = true;
    return WIN_HAL_OK;
}

/* =========================================================================
 * Zero-Malloc Multi-NIC Off-Grid LAN Discovery on Windows 11 (Port 4710)
 * ========================================================================= */
static struct in_addr win_multicast_group_addr(void) {
    struct in_addr grp;
    grp.s_addr = htonl(
        ((uint32_t)UHURA_LAN_MCAST_ADDR_0 << 24U) |
        ((uint32_t)UHURA_LAN_MCAST_ADDR_1 << 16U) |
        ((uint32_t)UHURA_LAN_MCAST_ADDR_2 << 8U)  |
        (uint32_t)UHURA_LAN_MCAST_ADDR_3
    );
    return grp;
}

static void refresh_win_ipv4_ifaces(WinLanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_open || (ctx->sock.handle == INVALID_SOCKET)) {
        return;
    }

    alignas(max_align_t) uint8_t tbl_buf[4096];
    ULONG tbl_size = (ULONG)sizeof(tbl_buf);
    memset(tbl_buf, 0, sizeof(tbl_buf));

    if (GetIpAddrTable((PMIB_IPADDRTABLE)tbl_buf, &tbl_size, FALSE) != NO_ERROR) {
        return;
    }

    const MIB_IPADDRTABLE *tbl = (const MIB_IPADDRTABLE *)tbl_buf;
    const struct in_addr mc    = win_multicast_group_addr();
    ctx->iface_count           = 0U;

    for (DWORD i = 0U;
         (i < tbl->dwNumEntries) && (ctx->iface_count < (uint8_t)UHURA_WIN_MAX_NET_IFACES);
         ++i) {
        const uint32_t ip_nbo = (uint32_t)tbl->table[i].dwAddr;
        uint32_t mask_nbo     = (uint32_t)tbl->table[i].dwMask;

        if (ip_nbo == 0U) {
            continue;
        }
        /* Skip 127.x.x.x loopback */
        if (((ntohl(ip_nbo) >> 24U) & 0xFFU) == 127U) {
            continue;
        }
        if (mask_nbo == 0U) {
            mask_nbo = htonl(0xFFFFFF00UL);
        }

        bool dup = false;
        for (uint8_t k = 0U; k < ctx->iface_count; ++k) {
            if (ctx->ifaces[k].iface_addr.s_addr == ip_nbo) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }

        struct in_addr if_addr;
        if_addr.s_addr = ip_nbo;

        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        mreq.imr_multiaddr = mc;
        mreq.imr_interface = if_addr;
        (void)setsockopt(
            ctx->sock.handle,
            IPPROTO_IP,
            IP_ADD_MEMBERSHIP,
            (const char *)&mreq,
            (int)sizeof(mreq)
        );

        ctx->ifaces[ctx->iface_count].iface_addr        = if_addr;
        ctx->ifaces[ctx->iface_count].bcast_addr.s_addr = (ip_nbo & mask_nbo) | (~mask_nbo);
        ctx->iface_count = (uint8_t)(ctx->iface_count + 1U);
    }
}

NODISCARD WinHalError WinLanDiscovery_open(WinLanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->sock.handle = INVALID_SOCKET;

    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return WIN_HAL_ERR_SOCKET_OPEN;
    }

    u_long nonblocking = 1UL;
    (void)ioctlsocket(s, (long)FIONBIO, &nonblocking);

    const char one = 1;
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, (int)sizeof(one));
    (void)setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, (int)sizeof(one));

    const DWORD mcast_ttl  = 1U;
    const DWORD mcast_loop = 1U;
    (void)setsockopt(
        s,
        IPPROTO_IP,
        IP_MULTICAST_TTL,
        (const char *)&mcast_ttl,
        (int)sizeof(mcast_ttl)
    );
    (void)setsockopt(
        s,
        IPPROTO_IP,
        IP_MULTICAST_LOOP,
        (const char *)&mcast_loop,
        (int)sizeof(mcast_loop)
    );

    struct sockaddr_in bind_sin;
    memset(&bind_sin, 0, sizeof(bind_sin));
    bind_sin.sin_family      = AF_INET;
    bind_sin.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_sin.sin_port        = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    if (bind(s, (const struct sockaddr *)&bind_sin, (int)sizeof(bind_sin)) == SOCKET_ERROR) {
        (void)closesocket(s);
        return WIN_HAL_ERR_SOCKET_BIND;
    }

    ctx->sock.handle = s;
    ctx->is_open     = true;
    refresh_win_ipv4_ifaces(ctx);
    return WIN_HAL_OK;
}

void WinLanDiscovery_close(WinLanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    if (ctx->sock.handle != INVALID_SOCKET) {
        (void)closesocket(ctx->sock.handle);
        ctx->sock.handle = INVALID_SOCKET;
    }
    ctx->iface_count = 0U;
    ctx->is_open     = false;
}

void WinLanDiscovery_broadcast_beacons(
    WinLanDiscovery_Owned *ctx,
    WinLanDiscoveryBeaconParams params
) {
    assert(ctx != NULL);
    if (!ctx->is_open || (ctx->sock.handle == INVALID_SOCKET) || (params.keyring == NULL)) {
        return;
    }

    refresh_win_ipv4_ifaces(ctx);

    struct sockaddr_in mcast_sin;
    memset(&mcast_sin, 0, sizeof(mcast_sin));
    mcast_sin.sin_family = AF_INET;
    mcast_sin.sin_addr   = win_multicast_group_addr();
    mcast_sin.sin_port   = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    struct sockaddr_in loop_sin;
    memset(&loop_sin, 0, sizeof(loop_sin));
    loop_sin.sin_family      = AF_INET;
    loop_sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    loop_sin.sin_port        = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    for (uint8_t k = 0U; k < params.keyring->count; ++k) {
        RandomNonce24 nonce = {0};
        if (WinCryptoHal_random_nonce24(&nonce) != WIN_HAL_OK) {
            continue;
        }

        LanBeaconPacket_Owned pkt = {0};
        if (LanBeacon_seal(&pkt, (LanBeaconSealParams){
                .kring_key      = &params.keyring->keys[k],
                .nonce          = nonce,
                .flags          = { .bits = (uint8_t)BEACON_FLAG_NONE },
                .audio_port     = params.local_audio_port,
                .boot_salt      = params.local_boot_salt,
                .sender_node_id = params.local_node_id,
                .sender_pubkey  = params.local_pubkey,
                .station_name   = params.station_name
            }) != BEACON_OK) {
            continue;
        }

        const ByteSlice_Loaned wire = LanBeaconPacket_loan(&pkt);

        for (uint8_t i = 0U; i < ctx->iface_count; ++i) {
            struct sockaddr_in bcast_sin;
            memset(&bcast_sin, 0, sizeof(bcast_sin));
            bcast_sin.sin_family = AF_INET;
            bcast_sin.sin_addr   = ctx->ifaces[i].bcast_addr;
            bcast_sin.sin_port   = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

            (void)sendto(
                ctx->sock.handle,
                (const char *)wire.data,
                (int)wire.len,
                0,
                (const struct sockaddr *)&bcast_sin,
                (int)sizeof(bcast_sin)
            );

            (void)setsockopt(
                ctx->sock.handle,
                IPPROTO_IP,
                IP_MULTICAST_IF,
                (const char *)&ctx->ifaces[i].iface_addr,
                (int)sizeof(struct in_addr)
            );
            (void)sendto(
                ctx->sock.handle,
                (const char *)wire.data,
                (int)wire.len,
                0,
                (const struct sockaddr *)&mcast_sin,
                (int)sizeof(mcast_sin)
            );
        }

        (void)sendto(
            ctx->sock.handle,
            (const char *)wire.data,
            (int)wire.len,
            0,
            (const struct sockaddr *)&loop_sin,
            (int)sizeof(loop_sin)
        );
    }
}

void WinLanDiscovery_poll_rx(
    WinLanDiscovery_Owned * restrict ctx,
    WinLanDiscoveryBeaconParams local_info,
    IntercomCore_Owned * restrict core,
    WinUdpTransport_Owned * restrict audio_udp,
    SwitchboardClient_Owned * restrict opt_sb_client,
    MonotonicTimeUs now
) {
    assert(ctx != NULL);
    assert(core != NULL);
    assert(audio_udp != NULL);

    if (!ctx->is_open || (ctx->sock.handle == INVALID_SOCKET) || (local_info.keyring == NULL)) {
        return;
    }

    for (size_t guard = 0U; guard < 32U; ++guard) {
        struct sockaddr_in src_sin;
        int src_len = (int)sizeof(src_sin);
        memset(&src_sin, 0, sizeof(src_sin));

        char buf[UHURA_LAN_BEACON_BYTES + 16U];
        const int n = recvfrom(
            ctx->sock.handle,
            buf,
            (int)sizeof(buf),
            0,
            (struct sockaddr *)&src_sin,
            &src_len
        );
        if (n == SOCKET_ERROR) {
            break;
        }
        if ((n != (int)UHURA_LAN_BEACON_BYTES) || (src_sin.sin_family != AF_INET)) {
            continue;
        }

        LanBeaconInfo opened = {0};
        if (LanBeacon_open_with_keyring(
                (ByteSlice_Loaned){ .data = (const uint8_t *)buf, .len = (size_t)n },
                local_info.keyring,
                &opened
            ) != BEACON_OK) {
            continue;
        }

        if (opened.sender_node_id.val == local_info.local_node_id.val) {
            continue;
        }

        StationId assigned_slot = { .id = 0U };
        if (IntercomCore_upsert_discovered_peer(
                core,
                (DiscoveredPeerParams){
                    .peer_node_id   = opened.sender_node_id,
                    .peer_pubkey    = opened.sender_pubkey,
                    .peer_boot_salt = opened.boot_salt,
                    .station_name   = opened.station_name,
                    .now            = now
                },
                &assigned_slot
            ) != CORE_OK) {
            continue;
        }

        (void)WinUdpTransport_set_peer_ipv4(audio_udp, (WinUdpPeerIpv4Params){
            .station   = assigned_slot,
            .ipv4_addr = src_sin.sin_addr,
            .port      = opened.audio_port
        });

        if (opt_sb_client != NULL) {
            SwitchboardClient_note_lan_peer(opt_sb_client, (SbClientLanNoteParams){
                .slot         = assigned_slot,
                .peer_node_id = opened.sender_node_id,
                .lan_endpoint = {
                    .ip   = { .addr_be = ntohl(src_sin.sin_addr.s_addr) },
                    .port = opened.audio_port
                },
                .now          = now
            });
        }

        /* Loop-free immediate Unicast-Echo reply */
        if (((opened.flags.bits & (uint8_t)BEACON_FLAG_UNICAST_REPLY) == 0U) &&
            (opened.matched_kring_index < local_info.keyring->count)) {
            RandomNonce24 reply_nonce = {0};
            if (WinCryptoHal_random_nonce24(&reply_nonce) == WIN_HAL_OK) {
                LanBeaconPacket_Owned reply_pkt = {0};
                if (LanBeacon_seal(&reply_pkt, (LanBeaconSealParams){
                        .kring_key      = &local_info.keyring->keys[opened.matched_kring_index],
                        .nonce          = reply_nonce,
                        .flags          = { .bits = (uint8_t)BEACON_FLAG_UNICAST_REPLY },
                        .audio_port     = local_info.local_audio_port,
                        .boot_salt      = local_info.local_boot_salt,
                        .sender_node_id = local_info.local_node_id,
                        .sender_pubkey  = local_info.local_pubkey,
                        .station_name   = local_info.station_name
                    }) == BEACON_OK) {
                    const ByteSlice_Loaned reply_wire = LanBeaconPacket_loan(&reply_pkt);
                    (void)sendto(
                        ctx->sock.handle,
                        (const char *)reply_wire.data,
                        (int)reply_wire.len,
                        0,
                        (const struct sockaddr *)&src_sin,
                        src_len
                    );
                }
            }
        }
    }
}
