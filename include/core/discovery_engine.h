#ifndef UHURA_CORE_DISCOVERY_ENGINE_H
#define UHURA_CORE_DISCOVERY_ENGINE_H

#include "core/intercom_core.h"
#include "core/lan_beacon.h"
#include "core/switchboard_proto.h"

/* =========================================================================
 * Off-Grid LAN Discovery Engine (pure, socket-free, host-tested)
 *
 * The protocol half of DESIGN_SECURITY_AND_DISCOVERY's 108 B LAN_BEACON:
 *   - build our sealed beacon for one kring (caller sends it to subnet
 *     broadcast + multicast 239.255.85.72:4710),
 *   - handle a received datagram: authenticate with the kring keyring, ignore
 *     our own reflections, upsert the peer into IntercomCore, return the
 *     peer's audio endpoint, and (for a normal beacon only) a sealed
 *     UNICAST_REPLY echo so pairing takes < 1 ms instead of up to 5 s.
 *     Replies are never answered again: the exchange is loop-free.
 * Platform adapters only move bytes (ESP32 now; Linux/Windows still carry an
 * equivalent copy in net_udp.c / net_winsock.c, to be migrated later).
 * ========================================================================= */

typedef struct {
    const KringKeyring_Owned *keyring;
    NodeId                    local_node_id;
    NodePublicKey             local_pubkey;
    BootSessionSalt           local_boot_salt;
    UdpPort                   local_audio_port;
    const char               *station_name;
} DiscoveryLocalInfo;

typedef struct {
    ByteSlice_Loaned datagram;
    SbUdpEndpoint    sender;      /* Source IPv4 (big-endian value) + UDP port */
    RandomNonce24    reply_nonce; /* Fresh random nonce for an optional echo */
    MonotonicTimeUs  now;
} DiscoveryRxParams;

typedef enum {
    DISCOVERY_RX_IGNORED_INVALID = 0, /* Wrong size, wrong kring or forged */
    DISCOVERY_RX_IGNORED_SELF,        /* Our own broadcast/multicast reflection */
    DISCOVERY_RX_PEER_REJECTED,       /* Authentic, but IntercomCore refused (e.g. full) */
    DISCOVERY_RX_PEER_UPDATED
} DiscoveryRxStatus;

typedef struct {
    StationId             slot;
    NodeId                peer_node_id;
    SbUdpEndpoint         audio_endpoint; /* Sender IP + the audio port in its beacon */
    char                  station_name[UHURA_LAN_BEACON_NAME_FIELD_LEN + 1U];
    bool                  send_reply;     /* Send `reply` unicast back to rx.sender */
    LanBeaconPacket_Owned reply;
} DiscoveryRxResult;

typedef struct {
    uint8_t       kring_index;
    RandomNonce24 nonce;
} DiscoveryBeaconParams;

NODISCARD BeaconError DiscoveryEngine_build_beacon(
    DiscoveryLocalInfo     local,
    DiscoveryBeaconParams  params,
    LanBeaconPacket_Owned *out
);

NODISCARD DiscoveryRxStatus DiscoveryEngine_on_datagram(
    IntercomCore_Owned *core,
    DiscoveryLocalInfo  local,
    DiscoveryRxParams   rx,
    DiscoveryRxResult  *out
);

#endif /* UHURA_CORE_DISCOVERY_ENGINE_H */
