#include "platform/esp32/net_udp_esp32.h"

#include "core/lan_beacon.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include <string.h>

static_assert((uint32_t)NET_UDP_RX_BUFFER_BYTES >= (uint32_t)UHURA_MAX_WIRE_BYTES, "RX buffer must hold any v2 datagram");

NODISCARD static struct sockaddr_in to_sockaddr(SbUdpEndpoint ep) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family      = AF_INET;
    sa.sin_port        = htons(ep.port.port);
    sa.sin_addr.s_addr = htonl(ep.ip.addr_be);
    return sa;
}

NODISCARD static SbUdpEndpoint from_sockaddr(const struct sockaddr_in *sa) {
    return (SbUdpEndpoint){
        .ip   = { .addr_be = ntohl(sa->sin_addr.s_addr) },
        .port = { .port = ntohs(sa->sin_port) }
    };
}

NODISCARD static int open_udp(uint16_t port, bool broadcast) {
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return -1;
    }
    const int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (broadcast) {
        /* lwIP (IP_SOF_BROADCAST[_RECV]) needs SO_BROADCAST to send AND receive broadcast */
        (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family      = AF_INET;
    sa.sin_port        = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
        (void)close(fd);
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    return fd;
}

NODISCARD NetUdpError NetUdp_open(NetUdp_Owned *ctx, UdpPort audio_port) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->audio_fd = open_udp(audio_port.port, false);
    ctx->disc_fd  = open_udp((uint16_t)UHURA_LAN_DISCOVERY_PORT, true);
    if (ctx->audio_fd < 0 || ctx->disc_fd < 0) {
        return NET_UDP_ERR_BIND;
    }
    const uint8_t ttl = 1U;   /* Multicast never leaves the home subnet */
    const uint8_t loop = 0U;  /* Do not hear our own multicast */
    (void)setsockopt(ctx->disc_fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    (void)setsockopt(ctx->disc_fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
    ctx->audio_port = audio_port;
    ctx->is_open    = true;
    return NET_UDP_OK;
}

NODISCARD static struct in_addr mcast_group(void) {
    struct in_addr g;
    g.s_addr = htonl(((uint32_t)UHURA_LAN_MCAST_ADDR_0 << 24U) | ((uint32_t)UHURA_LAN_MCAST_ADDR_1 << 16U) |
                     ((uint32_t)UHURA_LAN_MCAST_ADDR_2 << 8U) | (uint32_t)UHURA_LAN_MCAST_ADDR_3);
    return g;
}

void NetUdp_on_link(NetUdp_Owned *ctx, WifiStatus link) {
    assert(ctx != NULL);
    if (!ctx->is_open || link.state != WIFI_STATE_CONNECTED || link.ip.addr_be == 0U) {
        return;
    }
    if (link.ip.addr_be == ctx->joined_ip.addr_be) {
        return;
    }
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr        = mcast_group();
    mreq.imr_interface.s_addr = link.ip.addr_be; /* Raw lwIP value = network order */
    (void)setsockopt(ctx->disc_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    struct in_addr ifaddr;
    ifaddr.s_addr = link.ip.addr_be;
    (void)setsockopt(ctx->disc_fd, IPPROTO_IP, IP_MULTICAST_IF, &ifaddr, sizeof(ifaddr));
    ctx->joined_ip = link.ip;
    ctx->netmask   = link.netmask;
    ++ctx->stats.mcast_joins;
}

void NetUdp_set_peer(NetUdp_Owned *ctx, StationId station, SbUdpEndpoint endpoint) {
    assert(ctx != NULL);
    if (!StationId_is_valid(station)) {
        return;
    }
    ctx->peers[station.id]      = endpoint;
    ctx->peer_known[station.id] = true;
}

NODISCARD StationId NetUdp_station_for(const NetUdp_Owned *ctx, SbUdpEndpoint src) {
    assert(ctx != NULL);
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        if (ctx->peer_known[id] && ctx->peers[id].ip.addr_be == src.ip.addr_be &&
            ctx->peers[id].port.port == src.port.port) {
            return (StationId){ .id = id };
        }
    }
    return (StationId){ .id = 0U };
}

NODISCARD static NetUdpError recv_one(int fd, NetRxBuffer_Owned *out, SbUdpEndpoint *src) {
    struct sockaddr_in sa;
    socklen_t sl = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    const ssize_t n = recvfrom(fd, out->bytes, sizeof(out->bytes), MSG_DONTWAIT,
                               (struct sockaddr *)&sa, &sl);
    if (n <= 0) {
        out->len = 0U;
        return NET_UDP_WOULD_BLOCK;
    }
    out->len = (uint16_t)n;
    *src = from_sockaddr(&sa);
    return NET_UDP_OK;
}

NODISCARD NetUdpError NetUdp_recv_audio(NetUdp_Owned *ctx, NetRxBuffer_Owned *out, SbUdpEndpoint *src) {
    assert(ctx != NULL && out != NULL && src != NULL);
    if (!ctx->is_open) {
        return NET_UDP_ERR_NOT_OPEN;
    }
    const NetUdpError e = recv_one(ctx->audio_fd, out, src);
    if (e == NET_UDP_OK) {
        ++ctx->stats.audio_rx;
    }
    return e;
}

NODISCARD NetUdpError NetUdp_recv_discovery(NetUdp_Owned *ctx, NetRxBuffer_Owned *out, SbUdpEndpoint *src) {
    assert(ctx != NULL && out != NULL && src != NULL);
    if (!ctx->is_open) {
        return NET_UDP_ERR_NOT_OPEN;
    }
    const NetUdpError e = recv_one(ctx->disc_fd, out, src);
    if (e == NET_UDP_OK) {
        ++ctx->stats.beacon_rx;
    }
    return e;
}

void NetUdp_send_audio(NetUdp_Owned *ctx, TargetPeerMask recipients, ByteSlice_Loaned datagram) {
    assert(ctx != NULL);
    if (!ctx->is_open) {
        return;
    }
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        if (!ctx->peer_known[id] || !TargetPeerMask_contains(recipients, (StationId){ .id = id })) {
            continue;
        }
        const struct sockaddr_in sa = to_sockaddr(ctx->peers[id]);
        const ssize_t n = sendto(ctx->audio_fd, datagram.data, datagram.len, 0,
                                 (const struct sockaddr *)&sa, sizeof(sa));
        if (n == (ssize_t)datagram.len) {
            ++ctx->stats.audio_tx;
        } else {
            ++ctx->stats.audio_tx_errors;
        }
    }
}

void NetUdp_send_beacon(NetUdp_Owned *ctx, ByteSlice_Loaned beacon) {
    assert(ctx != NULL);
    if (!ctx->is_open || ctx->joined_ip.addr_be == 0U) {
        return; /* Not connected yet */
    }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port   = htons((uint16_t)UHURA_LAN_DISCOVERY_PORT);

    /* 1. Subnet broadcast: ip | ~netmask (raw lwIP values, both network order) */
    sa.sin_addr.s_addr = ctx->joined_ip.addr_be | ~ctx->netmask.addr_be;
    if (sendto(ctx->disc_fd, beacon.data, beacon.len, 0, (const struct sockaddr *)&sa, sizeof(sa)) ==
        (ssize_t)beacon.len) {
        ++ctx->stats.beacon_tx;
    }
    /* 2. Multicast 239.255.85.72 */
    sa.sin_addr = mcast_group();
    if (sendto(ctx->disc_fd, beacon.data, beacon.len, 0, (const struct sockaddr *)&sa, sizeof(sa)) ==
        (ssize_t)beacon.len) {
        ++ctx->stats.beacon_tx;
    }
}

void NetUdp_send_discovery_to(NetUdp_Owned *ctx, SbUdpEndpoint dest, ByteSlice_Loaned beacon) {
    assert(ctx != NULL);
    if (!ctx->is_open) {
        return;
    }
    const struct sockaddr_in sa = to_sockaddr(dest);
    if (sendto(ctx->disc_fd, beacon.data, beacon.len, 0, (const struct sockaddr *)&sa, sizeof(sa)) ==
        (ssize_t)beacon.len) {
        ++ctx->stats.beacon_tx;
    }
}

NODISCARD NetUdpStats NetUdp_stats(const NetUdp_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->stats;
}
