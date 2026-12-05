#ifndef UHURA_PLATFORM_ESP32_NET_UDP_H
#define UHURA_PLATFORM_ESP32_NET_UDP_H

#include "core/switchboard_proto.h"
#include "core/types.h"
#include "platform/esp32/net_wifi_esp32.h"

/* =========================================================================
 * ESP32 lwIP UDP Transport (docs/DESIGN_ESP32_BRINGUP.md B4b)
 *
 * - Audio socket on UDP 4711: 'UHUR' v2 speech/heartbeats, ALWAYS unicast
 *   to each recipient's endpoint (Invariant #4).
 * - Discovery socket on UDP 4710: the 108 B LAN_BEACON goes to the subnet
 *   broadcast AND multicast 239.255.85.72 (IGMP join, TTL 1); unicast echo
 *   replies go back to the sender. This is the only broadcast/multicast.
 * - Non-blocking, bounded receive loops; no dynamic allocation in this module.
 * - Endpoints use SbUdpEndpoint: IPv4 as a big-endian *value* (0xC0A80213 =
 *   192.168.2.19), the same convention as core/switchboard_proto.h.
 * ========================================================================= */

enum {
    NET_UDP_RX_BUFFER_BYTES = 512U
};

typedef enum {
    NET_UDP_OK = 0,
    NET_UDP_ERR_SOCKET,
    NET_UDP_ERR_BIND,
    NET_UDP_ERR_NOT_OPEN,
    NET_UDP_WOULD_BLOCK
} NetUdpError;

typedef struct {
    uint32_t audio_rx;
    uint32_t audio_tx;
    uint32_t audio_tx_errors;
    uint32_t beacon_rx;
    uint32_t beacon_tx;
    uint32_t mcast_joins;
} NetUdpStats;

typedef struct {
    uint8_t  bytes[NET_UDP_RX_BUFFER_BYTES];
    uint16_t len;
} NetRxBuffer_Owned;

typedef struct {
    int           audio_fd;
    int           disc_fd;
    UdpPort       audio_port;
    SbUdpEndpoint peers[UHURA_MAX_PEERS + 1U]; /* Index = StationId (1..16) */
    bool          peer_known[UHURA_MAX_PEERS + 1U];
    Ipv4AddrBe    joined_ip;   /* Raw lwIP value of the IP the multicast join used */
    Ipv4AddrBe    netmask;
    NetUdpStats   stats;
    bool          is_open;
} NetUdp_Owned;

NODISCARD NetUdpError NetUdp_open(NetUdp_Owned *ctx, UdpPort audio_port);

/* (Re)joins multicast after (re)connecting; cheap no-op if the IP is unchanged */
void NetUdp_on_link(NetUdp_Owned *ctx, WifiStatus link);

void NetUdp_set_peer(NetUdp_Owned *ctx, StationId station, SbUdpEndpoint endpoint);

/* Station whose endpoint matches src, or {0} if unknown (O(16) lookup) */
NODISCARD StationId NetUdp_station_for(const NetUdp_Owned *ctx, SbUdpEndpoint src);

NODISCARD NetUdpError NetUdp_recv_audio(NetUdp_Owned *ctx, NetRxBuffer_Owned *out, SbUdpEndpoint *src);
NODISCARD NetUdpError NetUdp_recv_discovery(NetUdp_Owned *ctx, NetRxBuffer_Owned *out, SbUdpEndpoint *src);

/* Unicast to every station in the mask that has a known endpoint */
void NetUdp_send_audio(NetUdp_Owned *ctx, TargetPeerMask recipients, ByteSlice_Loaned datagram);

/* Beacon: subnet broadcast + multicast group on UDP 4710 */
void NetUdp_send_beacon(NetUdp_Owned *ctx, ByteSlice_Loaned beacon);

/* Discovery unicast echo back to a beacon's sender */
void NetUdp_send_discovery_to(NetUdp_Owned *ctx, SbUdpEndpoint dest, ByteSlice_Loaned beacon);

NODISCARD NetUdpStats NetUdp_stats(const NetUdp_Owned *ctx);

#endif /* UHURA_PLATFORM_ESP32_NET_UDP_H */
