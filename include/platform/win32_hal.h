#ifndef UHURA_PLATFORM_WIN32_HAL_H
#define UHURA_PLATFORM_WIN32_HAL_H

#include "core/crypto_identity.h"
#include "core/intercom_core.h"
#include "core/lan_beacon.h"
#include "core/spsc_pcm_ring.h"
#include "core/switchboard_client.h"
#include "core/types.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <stdatomic.h>

/* =========================================================================
 * Thin Windows 11 Native HAL (Winsock2 + IPHLPAPI + BCrypt + WinMM + Win32 GDI)
 * Zero external DLLs, zero heap allocations, zero mutable globals.
 * ========================================================================= */
enum {
    UHURA_WINMM_BUF_COUNT    = 5U, /* 5 x 20 ms = 100 ms jitter-safe hardware audio ring */
    UHURA_WIN_IP_STR_MAX     = 64U,
    UHURA_WIN_MAX_NET_IFACES = 8U
};

typedef struct {
    SOCKET handle;
} WinSocketHandle;

typedef enum {
    WIN_HAL_OK = 0,
    WIN_HAL_ERR_WSA_INIT,
    WIN_HAL_ERR_SOCKET_OPEN,
    WIN_HAL_ERR_SOCKET_BIND,
    WIN_HAL_ERR_INVALID_ADDRESS,
    WIN_HAL_ERR_SEND_FAILED,
    WIN_HAL_ERR_WOULD_BLOCK,
    WIN_HAL_ERR_RECV_FAILED,
    WIN_HAL_ERR_AUDIO_OPEN,
    WIN_HAL_ERR_AUDIO_THREAD,
    WIN_HAL_ERR_RNG_FAILED,
    WIN_HAL_ERR_KEYFILE_IO
} WinHalError;

/* -------------------------------------------------------------------------
 * 0. Windows 11 CSPRNG (BCryptGenRandom) & Persistent uhura_node.key Storage
 * ------------------------------------------------------------------------- */
NODISCARD WinHalError WinCryptoHal_fill_entropy32(EntropySeed32 *out_seed);
NODISCARD WinHalError WinCryptoHal_random_nonce24(RandomNonce24 *out_nonce);
NODISCARD WinHalError WinCryptoHal_random_boot_salt(BootSessionSalt *out_salt);

/* If custom_keyfile_path is NULL/empty, uses uhura_node.key next to uhura.exe */
NODISCARD WinHalError WinCryptoHal_load_or_create_identity(
    const char *custom_keyfile_path,
    NodeKeypair_Owned *out_keypair
);

/* -------------------------------------------------------------------------
 * 1. Non-Blocking Winsock2 UDP Unicast Audio Transport
 * ------------------------------------------------------------------------- */
typedef struct {
    struct sockaddr_storage addr;
    int                     addr_len;
    bool                    is_configured;
} WinUdpEndpoint;

typedef struct {
    WSADATA         wsa_data;
    WinSocketHandle sock;
    ADDRESS_FAMILY  family;
    WinUdpEndpoint  peer_endpoints[UHURA_MAX_PEERS];
    bool            wsa_started;
    bool            is_open;
} WinUdpTransport_Owned;

typedef struct {
    const char *bind_ip;
    UdpPort     bind_port;
} WinUdpBindParams;

typedef struct {
    StationId   station;
    const char *ip_str;
    UdpPort     port;
} WinUdpPeerParams;

typedef struct {
    StationId      station;
    struct in_addr ipv4_addr;
    UdpPort        port;
} WinUdpPeerIpv4Params;

typedef struct {
    TargetPeerMask   recipients;
    ByteSlice_Loaned datagram;
} WinUdpFanoutParams;

NODISCARD WinHalError WinUdpTransport_open(
    WinUdpTransport_Owned *ctx,
    WinUdpBindParams params
);

void WinUdpTransport_close(WinUdpTransport_Owned *ctx);

NODISCARD WinHalError WinUdpTransport_set_peer_endpoint(
    WinUdpTransport_Owned *ctx,
    WinUdpPeerParams params
);

NODISCARD WinHalError WinUdpTransport_set_peer_ipv4(
    WinUdpTransport_Owned *ctx,
    WinUdpPeerIpv4Params params
);

NODISCARD WinHalError WinUdpTransport_send_fanout(
    const WinUdpTransport_Owned *ctx,
    WinUdpFanoutParams params
);

NODISCARD WinHalError WinUdpTransport_recv_next(
    const WinUdpTransport_Owned *ctx,
    WireDatagram_Owned *out_dgram,
    StationId *out_hinted_sender
);

NODISCARD WinHalError WinUdpTransport_resolve_server_spec(
    const char *host_port_spec,
    SbUdpEndpoint *out_endpoint
);

NODISCARD WinHalError WinUdpTransport_send_to_endpoint(
    const WinUdpTransport_Owned *ctx,
    SbUdpEndpoint destination,
    ByteSlice_Loaned datagram
);

NODISCARD WinHalError WinUdpTransport_recv_any(
    const WinUdpTransport_Owned *ctx,
    SbWirePacket_Owned *out_pkt,
    SbUdpEndpoint *out_source,
    StationId *out_hinted_sender
);

/* -------------------------------------------------------------------------
 * 1b. Zero-Malloc Multi-NIC Off-Grid LAN Discovery (UDP Port 4710)
 * ------------------------------------------------------------------------- */
typedef struct {
    struct in_addr iface_addr;
    struct in_addr bcast_addr;
} WinIpv4Iface;

typedef struct {
    WinSocketHandle sock;
    WinIpv4Iface    ifaces[UHURA_WIN_MAX_NET_IFACES];
    uint8_t         iface_count;
    bool            is_open;
} WinLanDiscovery_Owned;

typedef struct {
    const KringKeyring_Owned *keyring;
    NodeId                    local_node_id;
    NodePublicKey             local_pubkey;
    BootSessionSalt           local_boot_salt;
    UdpPort                   local_audio_port;
    const char               *station_name;
} WinLanDiscoveryBeaconParams;

NODISCARD WinHalError WinLanDiscovery_open(WinLanDiscovery_Owned *ctx);
void WinLanDiscovery_close(WinLanDiscovery_Owned *ctx);

void WinLanDiscovery_broadcast_beacons(
    WinLanDiscovery_Owned *ctx,
    WinLanDiscoveryBeaconParams params
);

void WinLanDiscovery_poll_rx(
    WinLanDiscovery_Owned * restrict ctx,
    WinLanDiscoveryBeaconParams local_info,
    IntercomCore_Owned * restrict core,
    WinUdpTransport_Owned * restrict audio_udp,
    SwitchboardClient_Owned * restrict opt_sb_client,
    MonotonicTimeUs now
);

/* -------------------------------------------------------------------------
 * 2. Low-Latency Event-Driven 10 ms Audio I/O (48 kHz Mono int16_t)
 * ------------------------------------------------------------------------- */
typedef enum {
    WIN_AUDIO_HARDWARE    = 0,
    WIN_AUDIO_SYNTH_NO_HW = 1
} WinAudioMode;

typedef struct {
    WinAudioMode mode;
} WinAudioConfigParams;

typedef struct {
    SpscPcmRing_Owned capture_ring;
    SpscPcmRing_Owned playback_ring;
    HWAVEIN           wave_in;
    HWAVEOUT          wave_out;
    HANDLE            audio_event;
    HANDLE            worker_thread;
    WAVEHDR           in_hdrs[UHURA_WINMM_BUF_COUNT];
    WAVEHDR           out_hdrs[UHURA_WINMM_BUF_COUNT];
    int16_t           in_pcm[UHURA_WINMM_BUF_COUNT][UHURA_SAMPLES_PER_FRAME];
    int16_t           out_pcm[UHURA_WINMM_BUF_COUNT][UHURA_SAMPLES_PER_FRAME];
    atomic_bool       stop_requested;
    atomic_bool       want_mic_active; /* On-demand mic: closed at idle for privacy & AV trust */
    WinAudioMode      mode;
    bool              playback_primed;
    bool              has_capture_hw;
    bool              has_playback_hw;
    bool              thread_started;
    bool              is_open;
} WinAudioHal_Owned;

NODISCARD WinHalError WinAudioHal_open_and_start(
    WinAudioHal_Owned *ctx,
    WinAudioConfigParams params
);

/* Opens/closes physical Windows microphone on-demand when PTT or 30s Care-Listen changes */
void WinAudioHal_set_mic_active(WinAudioHal_Owned *ctx, bool active);

void WinAudioHal_stop_and_close(WinAudioHal_Owned *ctx);

#endif /* UHURA_PLATFORM_WIN32_HAL_H */
