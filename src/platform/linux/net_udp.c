#include "platform/linux_hal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/ip.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static bool parse_numeric_sockaddr(
    const char *ip_str,
    UdpPort port,
    struct sockaddr_storage *out_storage,
    socklen_t *out_len
) {
    assert(out_storage != NULL);
    assert(out_len != NULL);
    memset(out_storage, 0, sizeof(*out_storage));

    const char *effective_ip = ((ip_str == NULL) || (ip_str[0] == '\0')) ? "0.0.0.0" : ip_str;

    struct sockaddr_in *sin4 = (struct sockaddr_in *)out_storage;
    if (inet_pton(AF_INET, effective_ip, &sin4->sin_addr) == 1) {
        sin4->sin_family = AF_INET;
        sin4->sin_port   = htons(port.port);
        *out_len         = (socklen_t)sizeof(struct sockaddr_in);
        return true;
    }

    struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)out_storage;
    if (inet_pton(AF_INET6, effective_ip, &sin6->sin6_addr) == 1) {
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port   = htons(port.port);
        *out_len          = (socklen_t)sizeof(struct sockaddr_in6);
        return true;
    }

    return false;
}

static bool sockaddr_matches_endpoint(
    const struct sockaddr_storage *a,
    socklen_t a_len,
    const UdpEndpoint *ep
) {
    if (!ep->is_configured || (a->ss_family != ep->addr.ss_family) || (a_len < ep->addr_len)) {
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

NODISCARD HalError UdpTransport_open(UdpTransport_Owned *ctx, UdpBindParams params) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->sock.fd = -1;

    struct sockaddr_storage bind_addr;
    socklen_t bind_len = 0U;
    if (!parse_numeric_sockaddr(params.bind_ip, params.bind_port, &bind_addr, &bind_len)) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    const int fd = socket(
        (int)bind_addr.ss_family,
        SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
        0
    );
    if (fd < 0) {
        return HAL_ERR_SOCKET_OPEN;
    }

    /* Unicast socket intentionally omits SO_REUSEADDR so the kernel rejects
     * duplicate port binds (e.g. client + switchboard on 4711) with EADDRINUSE. */

    /* Expedited Forwarding (DSCP EF = 0xB8) TOS hint for low-latency VoIP */
    if (bind_addr.ss_family == AF_INET) {
        const int tos_ef = 0xB8;
        (void)setsockopt(fd, IPPROTO_IP, IP_TOS, &tos_ef, (socklen_t)sizeof(tos_ef));
    }

    if (bind(fd, (const struct sockaddr *)&bind_addr, bind_len) < 0) {
        (void)close(fd);
        return HAL_ERR_SOCKET_BIND;
    }

    ctx->sock.fd = fd;
    ctx->family  = bind_addr.ss_family;
    ctx->is_open = true;
    return HAL_OK;
}

void UdpTransport_close(UdpTransport_Owned *ctx) {
    assert(ctx != NULL);
    if (ctx->is_open && (ctx->sock.fd >= 0)) {
        (void)close(ctx->sock.fd);
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->sock.fd = -1;
}

NODISCARD FileDesc UdpTransport_poll_fd(const UdpTransport_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->sock;
}

NODISCARD HalError UdpTransport_set_peer_endpoint(
    UdpTransport_Owned *ctx,
    UdpPeerEndpointParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_open);

    if (!StationId_is_valid(params.station) || (params.ip_str == NULL) || (params.port.port == 0U)) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    struct sockaddr_storage peer_addr;
    socklen_t peer_len = 0U;
    if (!parse_numeric_sockaddr(params.ip_str, params.port, &peer_addr, &peer_len)) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    if (peer_addr.ss_family != ctx->family) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    const size_t idx = (size_t)(params.station.id - 1U);
    ctx->peer_endpoints[idx].addr          = peer_addr;
    ctx->peer_endpoints[idx].addr_len      = peer_len;
    ctx->peer_endpoints[idx].is_configured = true;
    return HAL_OK;
}

NODISCARD HalError UdpTransport_set_peer_ipv4(
    UdpTransport_Owned *ctx,
    UdpPeerIpv4Params params
) {
    assert(ctx != NULL);
    assert(ctx->is_open);

    if (!StationId_is_valid(params.station) ||
        (params.port.port == 0U) ||
        (ctx->family != AF_INET)) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    const size_t idx = (size_t)(params.station.id - 1U);
    memset(&ctx->peer_endpoints[idx].addr, 0, sizeof(ctx->peer_endpoints[idx].addr));

    struct sockaddr_in *sin4 = (struct sockaddr_in *)&ctx->peer_endpoints[idx].addr;
    sin4->sin_family = AF_INET;
    sin4->sin_addr   = params.ipv4_addr;
    sin4->sin_port   = htons(params.port.port);

    ctx->peer_endpoints[idx].addr_len      = (socklen_t)sizeof(struct sockaddr_in);
    ctx->peer_endpoints[idx].is_configured = true;
    return HAL_OK;
}

NODISCARD HalError UdpTransport_send_fanout(
    const UdpTransport_Owned *ctx,
    UdpFanoutSendParams params
) {
    assert(ctx != NULL);
    assert(ctx->is_open);
    assert(params.datagram.data != NULL);
    assert(params.datagram.len > 0U);

    HalError status = HAL_OK;

    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        const StationId st = { .id = id };
        if (!TargetPeerMask_contains(params.recipients, st)) {
            continue;
        }

        const UdpEndpoint *ep = &ctx->peer_endpoints[id - 1U];
        if (!ep->is_configured) {
            continue;
        }

        const ssize_t sent = sendto(
            ctx->sock.fd,
            params.datagram.data,
            params.datagram.len,
            MSG_DONTWAIT,
            (const struct sockaddr *)&ep->addr,
            ep->addr_len
        );
        if (sent < 0) {
            status = HAL_ERR_SEND_FAILED;
        }
    }

    return status;
}

NODISCARD HalError UdpTransport_recv_next(
    const UdpTransport_Owned *ctx,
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
    socklen_t src_len = (socklen_t)sizeof(src_addr);
    memset(&src_addr, 0, sizeof(src_addr));

    uint8_t scratch[UHURA_MAX_WIRE_BYTES + 16U];
    const ssize_t nread = recvfrom(
        ctx->sock.fd,
        scratch,
        sizeof(scratch),
        MSG_DONTWAIT,
        (struct sockaddr *)&src_addr,
        &src_len
    );

    if (nread < 0) {
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) {
            return HAL_ERR_WOULD_BLOCK;
        }
        return HAL_ERR_RECV_FAILED;
    }

    if ((nread < (ssize_t)UHURA_WIRE_HEADER_BYTES) ||
        (nread > (ssize_t)UHURA_MAX_WIRE_BYTES)) {
        return HAL_ERR_RECV_FAILED;
    }

    if (out_hinted_sender != NULL) {
        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            if (sockaddr_matches_endpoint(&src_addr, src_len, &ctx->peer_endpoints[id - 1U])) {
                *out_hinted_sender = (StationId){ .id = id };
                break;
            }
        }
    }

    memcpy(out_dgram->bytes, scratch, (size_t)nread);
    out_dgram->len      = (uint16_t)nread;
    out_dgram->is_valid = true;
    return HAL_OK;
}

NODISCARD HalError UdpTransport_resolve_server_spec(
    const char *host_port_spec,
    SbUdpEndpoint *out_endpoint
) {
    assert(out_endpoint != NULL);
    *out_endpoint = (SbUdpEndpoint){0};

    if ((host_port_spec == NULL) || (host_port_spec[0] == '\0')) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    char host_buf[128];
    memset(host_buf, 0, sizeof(host_buf));
    uint16_t port_num = (uint16_t)UHURA_SB_DEFAULT_PORT;

    const char *colon = strrchr(host_port_spec, ':');
    if (colon != NULL) {
        const size_t hlen = (size_t)(colon - host_port_spec);
        if ((hlen == 0U) || (hlen >= sizeof(host_buf))) {
            return HAL_ERR_INVALID_ADDRESS;
        }
        memcpy(host_buf, host_port_spec, hlen);
        char *endp = NULL;
        const unsigned long pv = strtoul(colon + 1, &endp, 10);
        if ((endp == (colon + 1)) || (*endp != '\0') || (pv == 0UL) || (pv > 65535UL)) {
            return HAL_ERR_INVALID_ADDRESS;
        }
        port_num = (uint16_t)pv;
    } else {
        const size_t hlen = strlen(host_port_spec);
        if (hlen >= sizeof(host_buf)) {
            return HAL_ERR_INVALID_ADDRESS;
        }
        memcpy(host_buf, host_port_spec, hlen);
    }

    struct in_addr addr4;
    if (inet_pton(AF_INET, host_buf, &addr4) == 1) {
        out_endpoint->ip.addr_be = ntohl(addr4.s_addr);
        out_endpoint->port.port  = port_num;
        return HAL_OK;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo *res = NULL;
    if ((getaddrinfo(host_buf, NULL, &hints, &res) != 0) || (res == NULL)) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    const struct sockaddr_in *sin4 = (const struct sockaddr_in *)res->ai_addr;
    out_endpoint->ip.addr_be       = ntohl(sin4->sin_addr.s_addr);
    out_endpoint->port.port        = port_num;
    freeaddrinfo(res);
    return (out_endpoint->ip.addr_be != 0U) ? HAL_OK : HAL_ERR_INVALID_ADDRESS;
}

NODISCARD HalError UdpTransport_send_to_endpoint(
    const UdpTransport_Owned *ctx,
    SbUdpEndpoint destination,
    ByteSlice_Loaned datagram
) {
    assert(ctx != NULL);
    assert(ctx->is_open);

    if ((destination.ip.addr_be == 0U) ||
        (destination.port.port == 0U) ||
        (datagram.data == NULL) ||
        (datagram.len == 0U)) {
        return HAL_ERR_INVALID_ADDRESS;
    }

    struct sockaddr_in dst_sin;
    memset(&dst_sin, 0, sizeof(dst_sin));
    dst_sin.sin_family      = AF_INET;
    dst_sin.sin_addr.s_addr = htonl(destination.ip.addr_be);
    dst_sin.sin_port        = htons(destination.port.port);

    const ssize_t sent = sendto(
        ctx->sock.fd,
        datagram.data,
        datagram.len,
        MSG_DONTWAIT,
        (const struct sockaddr *)&dst_sin,
        (socklen_t)sizeof(dst_sin)
    );
    return (sent >= 0) ? HAL_OK : HAL_ERR_SEND_FAILED;
}

NODISCARD HalError UdpTransport_recv_any(
    const UdpTransport_Owned *ctx,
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
    socklen_t src_len = (socklen_t)sizeof(src_addr);
    memset(&src_addr, 0, sizeof(src_addr));

    const ssize_t nread = recvfrom(
        ctx->sock.fd,
        out_pkt->bytes,
        sizeof(out_pkt->bytes),
        MSG_DONTWAIT,
        (struct sockaddr *)&src_addr,
        &src_len
    );
    if (nread < 0) {
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) {
            return HAL_ERR_WOULD_BLOCK;
        }
        return HAL_ERR_RECV_FAILED;
    }
    if ((nread < (ssize_t)UHURA_WIRE_HEADER_BYTES) ||
        (nread > (ssize_t)UHURA_SB_MAX_PACKET_BYTES)) {
        return HAL_ERR_RECV_FAILED;
    }

    if (src_addr.ss_family == AF_INET) {
        const struct sockaddr_in *sin4 = (const struct sockaddr_in *)&src_addr;
        out_source->ip.addr_be         = ntohl(sin4->sin_addr.s_addr);
        out_source->port.port          = ntohs(sin4->sin_port);
    }

    if (out_hinted_sender != NULL) {
        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            if (sockaddr_matches_endpoint(&src_addr, src_len, &ctx->peer_endpoints[id - 1U])) {
                *out_hinted_sender = (StationId){ .id = id };
                break;
            }
        }
    }

    out_pkt->len      = (uint16_t)nread;
    out_pkt->is_valid = true;
    return HAL_OK;
}

/* =========================================================================
 * Zero-Malloc Multi-NIC Off-Grid LAN Discovery (UDP Port 4710)
 * ========================================================================= */
static struct in_addr multicast_group_addr(void) {
    struct in_addr grp;
    grp.s_addr = htonl(
        ((uint32_t)UHURA_LAN_MCAST_ADDR_0 << 24U) |
        ((uint32_t)UHURA_LAN_MCAST_ADDR_1 << 16U) |
        ((uint32_t)UHURA_LAN_MCAST_ADDR_2 << 8U)  |
        (uint32_t)UHURA_LAN_MCAST_ADDR_3
    );
    return grp;
}

static void refresh_linux_ipv4_ifaces(LanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_open || (ctx->sock.fd < 0)) {
        return;
    }

    struct ifreq ifr_list[16];
    memset(ifr_list, 0, sizeof(ifr_list));

    struct ifconf ifc;
    memset(&ifc, 0, sizeof(ifc));
    ifc.ifc_len = (int)sizeof(ifr_list);
    ifc.ifc_req = ifr_list;

    if (ioctl(ctx->sock.fd, SIOCGIFCONF, &ifc) < 0) {
        return;
    }

    const size_t num_reqs   = (size_t)ifc.ifc_len / sizeof(struct ifreq);
    const struct in_addr mc = multicast_group_addr();
    ctx->iface_count        = 0U;

    for (size_t i = 0U; (i < num_reqs) && (ctx->iface_count < (uint8_t)UHURA_MAX_NET_IFACES); ++i) {
        if (ifr_list[i].ifr_addr.sa_family != AF_INET) {
            continue;
        }

        const struct sockaddr_in *sin_ip = (const struct sockaddr_in *)&ifr_list[i].ifr_addr;
        const struct in_addr ip_addr     = sin_ip->sin_addr;
        if (ip_addr.s_addr == 0U) {
            continue;
        }

        struct ifreq flags_req;
        memset(&flags_req, 0, sizeof(flags_req));
        memcpy(flags_req.ifr_name, ifr_list[i].ifr_name, IFNAMSIZ);
        if (ioctl(ctx->sock.fd, SIOCGIFFLAGS, &flags_req) < 0) {
            continue;
        }
        if (((flags_req.ifr_flags & IFF_UP) == 0) || ((flags_req.ifr_flags & IFF_LOOPBACK) != 0)) {
            continue;
        }

        struct ifreq mask_req;
        memset(&mask_req, 0, sizeof(mask_req));
        memcpy(mask_req.ifr_name, ifr_list[i].ifr_name, IFNAMSIZ);
        uint32_t mask_nbo = htonl(0xFFFFFF00UL);
        if (ioctl(ctx->sock.fd, SIOCGIFNETMASK, &mask_req) == 0) {
            const struct sockaddr_in *sin_mask = (const struct sockaddr_in *)&mask_req.ifr_addr;
            if (sin_mask->sin_addr.s_addr != 0U) {
                mask_nbo = sin_mask->sin_addr.s_addr;
            }
        }

        /* Deduplicate if same IPv4 already added */
        bool dup = false;
        for (uint8_t k = 0U; k < ctx->iface_count; ++k) {
            if (ctx->ifaces[k].iface_addr.s_addr == ip_addr.s_addr) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }

        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        mreq.imr_multiaddr = mc;
        mreq.imr_interface = ip_addr;
        (void)setsockopt(
            ctx->sock.fd,
            IPPROTO_IP,
            IP_ADD_MEMBERSHIP,
            &mreq,
            (socklen_t)sizeof(mreq)
        );

        ctx->ifaces[ctx->iface_count].iface_addr        = ip_addr;
        ctx->ifaces[ctx->iface_count].bcast_addr.s_addr = (ip_addr.s_addr & mask_nbo) | (~mask_nbo);
        ctx->iface_count = (uint8_t)(ctx->iface_count + 1U);
    }
}

NODISCARD HalError LanDiscovery_open(LanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->sock.fd = -1;

    const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return HAL_ERR_SOCKET_OPEN;
    }

    const int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof(one));
#ifdef SO_REUSEPORT
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, (socklen_t)sizeof(one));
#endif
    (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, (socklen_t)sizeof(one));

    const unsigned char mcast_ttl  = 1U;
    const unsigned char mcast_loop = 1U;
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &mcast_ttl, (socklen_t)sizeof(mcast_ttl));
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &mcast_loop, (socklen_t)sizeof(mcast_loop));

    struct sockaddr_in bind_sin;
    memset(&bind_sin, 0, sizeof(bind_sin));
    bind_sin.sin_family      = AF_INET;
    bind_sin.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_sin.sin_port        = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    if (bind(fd, (const struct sockaddr *)&bind_sin, (socklen_t)sizeof(bind_sin)) < 0) {
        (void)close(fd);
        return HAL_ERR_SOCKET_BIND;
    }

    ctx->sock.fd = fd;
    ctx->is_open = true;
    refresh_linux_ipv4_ifaces(ctx);
    return HAL_OK;
}

void LanDiscovery_close(LanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    if (ctx->is_open && (ctx->sock.fd >= 0)) {
        (void)close(ctx->sock.fd);
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->sock.fd = -1;
}

NODISCARD FileDesc LanDiscovery_poll_fd(const LanDiscovery_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->sock;
}

void LanDiscovery_broadcast_beacons(
    LanDiscovery_Owned *ctx,
    LanDiscoveryBeaconParams params
) {
    assert(ctx != NULL);
    if (!ctx->is_open || (ctx->sock.fd < 0) || (params.keyring == NULL)) {
        return;
    }

    refresh_linux_ipv4_ifaces(ctx);

    struct sockaddr_in mcast_sin;
    memset(&mcast_sin, 0, sizeof(mcast_sin));
    mcast_sin.sin_family = AF_INET;
    mcast_sin.sin_addr   = multicast_group_addr();
    mcast_sin.sin_port   = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    struct sockaddr_in loop_sin;
    memset(&loop_sin, 0, sizeof(loop_sin));
    loop_sin.sin_family      = AF_INET;
    loop_sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    loop_sin.sin_port        = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    for (uint8_t k = 0U; k < params.keyring->count; ++k) {
        RandomNonce24 nonce = {0};
        if (LinuxCryptoHal_random_nonce24(&nonce) != HAL_OK) {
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

        /* Send on every active non-loopback IPv4 adapter: Subnet-Broadcast + Multicast */
        for (uint8_t i = 0U; i < ctx->iface_count; ++i) {
            struct sockaddr_in bcast_sin;
            memset(&bcast_sin, 0, sizeof(bcast_sin));
            bcast_sin.sin_family = AF_INET;
            bcast_sin.sin_addr   = ctx->ifaces[i].bcast_addr;
            bcast_sin.sin_port   = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

            (void)sendto(
                ctx->sock.fd,
                wire.data,
                wire.len,
                MSG_DONTWAIT,
                (const struct sockaddr *)&bcast_sin,
                (socklen_t)sizeof(bcast_sin)
            );

            (void)setsockopt(
                ctx->sock.fd,
                IPPROTO_IP,
                IP_MULTICAST_IF,
                &ctx->ifaces[i].iface_addr,
                (socklen_t)sizeof(struct in_addr)
            );
            (void)sendto(
                ctx->sock.fd,
                wire.data,
                wire.len,
                MSG_DONTWAIT,
                (const struct sockaddr *)&mcast_sin,
                (socklen_t)sizeof(mcast_sin)
            );
        }

        /* Also send to 127.0.0.1:4710 so offline same-host multi-instance tests work */
        (void)sendto(
            ctx->sock.fd,
            wire.data,
            wire.len,
            MSG_DONTWAIT,
            (const struct sockaddr *)&loop_sin,
            (socklen_t)sizeof(loop_sin)
        );
    }
}

void LanDiscovery_poll_rx(
    LanDiscovery_Owned * restrict ctx,
    LanDiscoveryBeaconParams local_info,
    IntercomCore_Owned * restrict core,
    UdpTransport_Owned * restrict audio_udp,
    SwitchboardClient_Owned * restrict opt_sb_client,
    MonotonicTimeUs now
) {
    assert(ctx != NULL);
    assert(core != NULL);
    assert(audio_udp != NULL);

    if (!ctx->is_open || (ctx->sock.fd < 0) || (local_info.keyring == NULL)) {
        return;
    }

    for (size_t guard = 0U; guard < 32U; ++guard) {
        struct sockaddr_in src_sin;
        socklen_t src_len = (socklen_t)sizeof(src_sin);
        memset(&src_sin, 0, sizeof(src_sin));

        uint8_t buf[UHURA_LAN_BEACON_BYTES + 16U];
        const ssize_t n = recvfrom(
            ctx->sock.fd,
            buf,
            sizeof(buf),
            MSG_DONTWAIT,
            (struct sockaddr *)&src_sin,
            &src_len
        );
        if (n < 0) {
            break;
        }
        if ((n != (ssize_t)UHURA_LAN_BEACON_BYTES) || (src_sin.sin_family != AF_INET)) {
            continue;
        }

        LanBeaconInfo opened = {0};
        if (LanBeacon_open_with_keyring(
                (ByteSlice_Loaned){ .data = buf, .len = (size_t)n },
                local_info.keyring,
                &opened
            ) != BEACON_OK) {
            continue;
        }

        /* Ignore our own reflected broadcast/multicast beacons */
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

        (void)UdpTransport_set_peer_ipv4(audio_udp, (UdpPeerIpv4Params){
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

        /* Loop-free immediate Unicast-Echo reply (< 1 ms pairing!) */
        if (((opened.flags.bits & (uint8_t)BEACON_FLAG_UNICAST_REPLY) == 0U) &&
            (opened.matched_kring_index < local_info.keyring->count)) {
            RandomNonce24 reply_nonce = {0};
            if (LinuxCryptoHal_random_nonce24(&reply_nonce) == HAL_OK) {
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
                        ctx->sock.fd,
                        reply_wire.data,
                        reply_wire.len,
                        MSG_DONTWAIT,
                        (const struct sockaddr *)&src_sin,
                        src_len
                    );
                }
            }
        }
    }
}
