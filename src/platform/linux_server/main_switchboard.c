#include "core/switchboard_engine.h"
#include "core/switchboard_proto.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * UHURA Switchboard Server Daemon (Single-Threaded Linux epoll in Pure C23)
 *
 * - Zero dynamic memory allocation (0 malloc/free)
 * - Zero mutable global variables (ServerRuntime_Owned lives in main())
 * - Zero OpenSSL / ALSA / pthread / database runtime dependencies
 * - Live SIGHUP hot-reload of allowed_kringen.conf without dropping calls
 * - Atomic /run/uhura/status.json writer for decoupled Django dashboard
 * ========================================================================= */
enum {
    SRV_PATH_MAX        = 256U,
    SRV_IP_STR_MAX      = 64U,
    SRV_MAX_CLI_KRINGEN = 16U,
    SRV_KRING_ARG_MAX   = 80U,
    SRV_MAX_UDP_SOCKS   = 2U,

    EV_TAG_UDP_PRIMARY  = 1U,
    EV_TAG_UDP_ALT      = 2U,
    EV_TAG_TIMER        = 3U,
    EV_TAG_SIGNAL       = 4U
};

typedef struct {
    int fd;
} ServerFd;

typedef struct {
    SwitchboardEngine_Owned engine;
    ServerFd                epoll_fd;
    ServerFd                udp_socks[SRV_MAX_UDP_SOCKS];
    UdpPort                 udp_ports[SRV_MAX_UDP_SOCKS];
    ServerFd                timer_fd;
    ServerFd                signal_fd;
    MonotonicTimeUs         started_at;
    char                    bind_ip[SRV_IP_STR_MAX];
    char                    config_path[SRV_PATH_MAX];
    char                    status_json_path[SRV_PATH_MAX];
    char                    cli_kringen[SRV_MAX_CLI_KRINGEN][SRV_KRING_ARG_MAX];
    size_t                  cli_kring_count;
} ServerRuntime_Owned;

static MonotonicTimeUs server_monotonic_us(void) {
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t sec_us  = (uint64_t)ts.tv_sec * 1000000ULL;
    const uint64_t nsec_us = (uint64_t)ts.tv_nsec / 1000ULL;
    return (MonotonicTimeUs){ .us = sec_us + nsec_us };
}

static void copy_str_bounded(char *dst, size_t cap, const char *src) {
    assert(dst != NULL);
    assert(cap > 0U);
    memset(dst, 0, cap);
    if (src == NULL) {
        return;
    }
    for (size_t i = 0U; i < (cap - 1U); ++i) {
        if (src[i] == '\0') {
            break;
        }
        dst[i] = src[i];
    }
}

static char *trim_ws(char *s) {
    while ((*s != '\0') && isspace((unsigned char)*s)) {
        ++s;
    }
    size_t len = strlen(s);
    while ((len > 0U) && isspace((unsigned char)s[len - 1U])) {
        s[len - 1U] = '\0';
        --len;
    }
    return s;
}

static bool parse_u16_arg(const char *s, uint16_t *out_val) {
    if ((s == NULL) || (s[0] == '\0') || (out_val == NULL)) {
        return false;
    }
    char *endp = NULL;
    const unsigned long v = strtoul(s, &endp, 10);
    if ((endp == s) || (*endp != '\0') || (v > 65535UL)) {
        return false;
    }
    *out_val = (uint16_t)v;
    return true;
}

NODISCARD static bool fill_csprng(uint8_t *dst, size_t len) {
    size_t done = 0U;
    for (size_t guard = 0U; (guard < 64U) && (done < len); ++guard) {
        const ssize_t n = getrandom(&dst[done], len - done, 0U);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        done += (size_t)n;
    }
    return (done == len);
}

NODISCARD static ServerFd open_udp_server_socket(const char *bind_ip, UdpPort port) {
    struct sockaddr_in sin4;
    memset(&sin4, 0, sizeof(sin4));
    sin4.sin_family = AF_INET;
    sin4.sin_port   = htons(port.port);

    const char *ip = ((bind_ip == NULL) || (bind_ip[0] == '\0')) ? "0.0.0.0" : bind_ip;
    if (inet_pton(AF_INET, ip, &sin4.sin_addr) != 1) {
        return (ServerFd){ .fd = -1 };
    }

    const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return (ServerFd){ .fd = -1 };
    }

    /* Omit SO_REUSEADDR on unicast UDP so duplicate server/client binds fail with EADDRINUSE */
    const int tos_ef = 0xB8;
    const int rcvbuf = 1048576;
    const int sndbuf = 1048576;
    (void)setsockopt(fd, IPPROTO_IP, IP_TOS, &tos_ef, (socklen_t)sizeof(tos_ef));
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, (socklen_t)sizeof(rcvbuf));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, (socklen_t)sizeof(sndbuf));

    if (bind(fd, (const struct sockaddr *)&sin4, (socklen_t)sizeof(sin4)) < 0) {
        (void)close(fd);
        return (ServerFd){ .fd = -1 };
    }
    return (ServerFd){ .fd = fd };
}

NODISCARD static ServerFd create_2s_timerfd(void) {
    const int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (tfd < 0) {
        return (ServerFd){ .fd = -1 };
    }
    struct itimerspec its = {
        .it_interval = { .tv_sec = 2, .tv_nsec = 0L },
        .it_value    = { .tv_sec = 2, .tv_nsec = 0L }
    };
    if (timerfd_settime(tfd, 0, &its, NULL) < 0) {
        (void)close(tfd);
        return (ServerFd){ .fd = -1 };
    }
    return (ServerFd){ .fd = tfd };
}

NODISCARD static ServerFd create_server_signalfd(void) {
    sigset_t mask;
    (void)sigemptyset(&mask);
    (void)sigaddset(&mask, SIGINT);
    (void)sigaddset(&mask, SIGTERM);
    (void)sigaddset(&mask, SIGHUP);

    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        return (ServerFd){ .fd = -1 };
    }
    const int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    return (ServerFd){ .fd = sfd };
}

/* Parses allowed_kringen.conf + CLI --kring entries into SwitchboardEngine */
NODISCARD static size_t reload_kringen_configuration(ServerRuntime_Owned *srv) {
    assert(srv != NULL);
    SwitchboardEngine_begin_reload(&srv->engine);
    size_t loaded_count = 0U;

    /* 1. CLI --kring entries */
    for (size_t i = 0U; i < srv->cli_kring_count; ++i) {
        const char *kr = srv->cli_kringen[i];
        if (SwitchboardEngine_add_kring_by_name(&srv->engine, (SbAddKringNameParams){
                .label      = kr,
                .kring_name = { .data = (const uint8_t *)kr, .len = strlen(kr) }
            }) == SB_ENG_OK) {
            loaded_count += 1U;
        }
    }

    /* 2. Optional config file (supports both "kring = ..." and Zero-Knowledge "token = label:hex64") */
    if (srv->config_path[0] != '\0') {
        FILE *fp = fopen(srv->config_path, "r");
        if (fp != NULL) {
            char line[256];
            for (size_t guard = 0U;
                 (guard < 256U) && (fgets(line, (int)sizeof(line), fp) != NULL);
                 ++guard) {
                char *trimmed = trim_ws(line);
                if ((trimmed[0] == '\0') || (trimmed[0] == '#') || (trimmed[0] == ';')) {
                    continue;
                }
                char *eq = strchr(trimmed, '=');
                if (eq == NULL) {
                    continue;
                }
                *eq = '\0';
                const char *key = trim_ws(trimmed);
                char *val       = trim_ws(eq + 1);

                if (strcmp(key, "kring") == 0) {
                    if (val[0] != '\0') {
                        if (SwitchboardEngine_add_kring_by_name(&srv->engine, (SbAddKringNameParams){
                                .label      = val,
                                .kring_name = { .data = (const uint8_t *)val, .len = strlen(val) }
                            }) == SB_ENG_OK) {
                            loaded_count += 1U;
                        }
                    }
                } else if (strcmp(key, "token") == 0) {
                    /* Format: "label:0123456789abcdef..." (64 hex chars) or bare 64 hex chars */
                    const char *label_str = "zk-kring";
                    char *hex_part        = val;
                    char *colon           = strchr(val, ':');
                    if (colon != NULL) {
                        *colon    = '\0';
                        label_str = trim_ws(val);
                        hex_part  = trim_ws(colon + 1);
                    }
                    SbAuthKey_Owned parsed_key = {0};
                    if (SbProto_parse_auth_token(
                            (ByteSlice_Loaned){
                                .data = (const uint8_t *)hex_part,
                                .len  = strlen(hex_part)
                            },
                            &parsed_key
                        ) == SB_PROTO_OK) {
                        if (SwitchboardEngine_add_kring_by_key(&srv->engine, (SbAddKringKeyParams){
                                .label    = label_str,
                                .auth_key = &parsed_key
                            }) == SB_ENG_OK) {
                            loaded_count += 1U;
                        }
                        SbAuthKey_wipe(&parsed_key);
                    }
                }
            }
            (void)fclose(fp);
        }
    }

    SwitchboardEngine_commit_reload(&srv->engine);
    return loaded_count;
}

static void sanitize_json_label(char *dst, size_t cap, const char *src) {
    size_t w = 0U;
    for (size_t i = 0U; (src[i] != '\0') && ((w + 1U) < cap); ++i) {
        const unsigned char c = (unsigned char)src[i];
        if ((c >= 32U) && (c < 127U) && (c != '"') && (c != '\\')) {
            dst[w++] = (char)c;
        }
    }
    dst[w] = '\0';
}

/* Atomically writes /run/uhura/status.json (via .tmp + rename) for Django dashboard */
static void write_status_json_atomic(const ServerRuntime_Owned *srv, MonotonicTimeUs now) {
    if (srv->status_json_path[0] == '\0') {
        return;
    }

    char tmp_path[SRV_PATH_MAX + 8U];
    (void)snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", srv->status_json_path);

    char json_buf[4096];
    size_t pos = 0U;

    size_t active_kringen = 0U;
    size_t total_peers    = 0U;
    for (size_t k = 0U; k < (size_t)UHURA_SB_MAX_KRINGEN; ++k) {
        const SbKringSlot_Owned *kr = &srv->engine.kringen[k];
        if (!kr->is_configured) {
            continue;
        }
        active_kringen += 1U;
        for (size_t p = 0U; p < (size_t)UHURA_SB_MAX_PEERS_PER_KRING; ++p) {
            if (kr->peers[p].is_active) {
                total_peers += 1U;
            }
        }
    }

    const uint64_t uptime_sec =
        (now.us >= srv->started_at.us) ? ((now.us - srv->started_at.us) / 1000000ULL) : 0ULL;

    const int n_hdr = snprintf(
        json_buf,
        sizeof(json_buf),
        "{\n"
        "  \"uptime_sec\": %" PRIu64 ",\n"
        "  \"active_kringen\": %zu,\n"
        "  \"online_peers\": %zu,\n"
        "  \"stats\": {\n"
        "    \"registers_ok\": %" PRIu64 ",\n"
        "    \"cookie_challenges\": %" PRIu64 ",\n"
        "    \"relays_forwarded\": %" PRIu64 ",\n"
        "    \"dropped_rate_limit\": %" PRIu64 ",\n"
        "    \"dropped_unauth\": %" PRIu64 "\n"
        "  },\n"
        "  \"kringen\": [",
        uptime_sec,
        active_kringen,
        total_peers,
        srv->engine.stat_registers_ok,
        srv->engine.stat_cookie_challenges,
        srv->engine.stat_relays_forwarded,
        srv->engine.stat_dropped_rate_limit,
        srv->engine.stat_dropped_unauth
    );
    if ((n_hdr <= 0) || ((size_t)n_hdr >= sizeof(json_buf))) {
        return;
    }
    pos = (size_t)n_hdr;

    bool first_kr = true;
    for (size_t k = 0U; k < (size_t)UHURA_SB_MAX_KRINGEN; ++k) {
        const SbKringSlot_Owned *kr = &srv->engine.kringen[k];
        if (!kr->is_configured) {
            continue;
        }
        size_t pcount = 0U;
        for (size_t p = 0U; p < (size_t)UHURA_SB_MAX_PEERS_PER_KRING; ++p) {
            if (kr->peers[p].is_active) {
                pcount += 1U;
            }
        }

        char safe_lbl[UHURA_SB_LABEL_MAX];
        sanitize_json_label(safe_lbl, sizeof(safe_lbl), kr->label);

        const int n_item = snprintf(
            &json_buf[pos],
            sizeof(json_buf) - pos,
            "%s\n    { \"label\": \"%s\", \"online_peers\": %zu }",
            first_kr ? "" : ",",
            safe_lbl,
            pcount
        );
        if ((n_item <= 0) || (((size_t)n_item + pos + 16U) >= sizeof(json_buf))) {
            break;
        }
        pos     += (size_t)n_item;
        first_kr = false;
    }

    const int n_tail = snprintf(&json_buf[pos], sizeof(json_buf) - pos, "\n  ]\n}\n");
    if ((n_tail <= 0) || (((size_t)n_tail + pos) >= sizeof(json_buf))) {
        return;
    }
    pos += (size_t)n_tail;

    const int fd = open(
        tmp_path,
        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
        S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH
    );
    if (fd < 0) {
        return;
    }
    const ssize_t wr = write(fd, json_buf, pos);
    (void)close(fd);
    if (wr == (ssize_t)pos) {
        (void)rename(tmp_path, srv->status_json_path);
    } else {
        (void)unlink(tmp_path);
    }
}

static void drain_udp_socket(ServerRuntime_Owned *srv, uint8_t sock_idx, MonotonicTimeUs now) {
    assert(srv != NULL);
    assert(sock_idx < (uint8_t)SRV_MAX_UDP_SOCKS);

    const int in_fd = srv->udp_socks[sock_idx].fd;
    if (in_fd < 0) {
        return;
    }

    for (size_t guard = 0U; guard < 64U; ++guard) {
        struct sockaddr_in src_sin;
        socklen_t src_len = (socklen_t)sizeof(src_sin);
        memset(&src_sin, 0, sizeof(src_sin));

        uint8_t rx_buf[UHURA_SB_MAX_PACKET_BYTES];
        const ssize_t nread = recvfrom(
            in_fd,
            rx_buf,
            sizeof(rx_buf),
            MSG_DONTWAIT,
            (struct sockaddr *)&src_sin,
            &src_len
        );
        if (nread < 0) {
            break;
        }
        if ((nread == 0) || (src_sin.sin_family != AF_INET)) {
            continue;
        }

        /* Only draw OS entropy when sealing a control reply (15s SB_REGISTER = 188 B).
         * 100 pkt/s SB_RELAY voice forwarding runs with 0 extra syscalls! */
        RandomNonce24 reply_nonce = {0};
        if ((size_t)nread == (size_t)UHURA_SB_REGISTER_BYTES) {
            if (!fill_csprng(reply_nonce.bytes, sizeof(reply_nonce.bytes))) {
                continue;
            }
        }

        const SbUdpEndpoint sender_wan = {
            .ip   = { .addr_be = ntohl(src_sin.sin_addr.s_addr) },
            .port = { .port    = ntohs(src_sin.sin_port) }
        };

        SbEngineAction_Owned action = {0};
        SwitchboardEngine_handle_packet(
            &srv->engine,
            (SbEnginePacketParams){
                .sender_wan           = sender_wan,
                .raw_packet           = { .data = rx_buf, .len = (size_t)nread },
                .reply_nonce          = reply_nonce,
                .now                  = now,
                .arrival_socket_index = sock_idx
            },
            &action
        );

        if ((action.kind == SB_ACTION_SEND_REPLY) ||
            (action.kind == SB_ACTION_FORWARD_DATAGRAM)) {
            const uint8_t out_idx = (action.egress_socket_index < (uint8_t)SRV_MAX_UDP_SOCKS)
                                    ? action.egress_socket_index
                                    : sock_idx;
            int out_fd = srv->udp_socks[out_idx].fd;
            if (out_fd < 0) {
                out_fd = in_fd;
            }

            struct sockaddr_in dst_sin;
            memset(&dst_sin, 0, sizeof(dst_sin));
            dst_sin.sin_family      = AF_INET;
            dst_sin.sin_addr.s_addr = htonl(action.target_wan.ip.addr_be);
            dst_sin.sin_port        = htons(action.target_wan.port.port);

            const ByteSlice_Loaned out_slice = SbWirePacket_loan(&action.packet);
            (void)sendto(
                out_fd,
                out_slice.data,
                out_slice.len,
                MSG_DONTWAIT,
                (const struct sockaddr *)&dst_sin,
                (socklen_t)sizeof(dst_sin)
            );
        }
    }
}

static void print_server_usage(const char *prog) {
    (void)fprintf(
        stderr,
        "UHURA Switchboard Daemon (C23 epoll, Zero-Malloc, Zero-Knowledge Ready)\n\n"
        "Gebruik:\n"
        "  %s [--config <allowed_kringen.conf>] [--kring <KringNaam>]\n"
        "     [--bind <IPv4>] [--port <4711>] [--alt-port <443>]\n"
        "     [--status-json </run/uhura/status.json>]\n\n"
        "Zero-Knowledge Token Generator (draai op je eigen pc om op de VPS te zetten):\n"
        "  %s --print-token <KringNaam>\n",
        prog,
        prog
    );
}

int main(int argc, char **argv) {
    ServerRuntime_Owned srv;
    memset(&srv, 0, sizeof(srv));
    srv.epoll_fd.fd     = -1;
    srv.udp_socks[0].fd = -1;
    srv.udp_socks[1].fd = -1;
    srv.timer_fd.fd     = -1;
    srv.signal_fd.fd    = -1;
    srv.udp_ports[0]    = (UdpPort){ .port = (uint16_t)UHURA_SB_DEFAULT_PORT };
    srv.udp_ports[1]    = (UdpPort){ .port = 0U };
    copy_str_bounded(srv.bind_ip, sizeof(srv.bind_ip), "0.0.0.0");

    for (int i = 1; i < argc; ++i) {
        if ((strcmp(argv[i], "--help") == 0) || (strcmp(argv[i], "-h") == 0)) {
            print_server_usage(argv[0]);
            return 0;
        } else if ((strcmp(argv[i], "--print-token") == 0) && ((i + 1) < argc)) {
            const char *kr = argv[++i];
            SbAuthKey_Owned key = SbProto_derive_auth_key(
                (ByteSlice_Loaned){ .data = (const uint8_t *)kr, .len = strlen(kr) }
            );
            const SbAuthTokenHex hex = SbProto_format_auth_token(&key);
            (void)fprintf(stdout, "# Zero-Knowledge Switchboard regel (bevat GEEN KringKey!):\n");
            (void)fprintf(stdout, "token = kring:%s\n", hex.chars);
            SbAuthKey_wipe(&key);
            return 0;
        } else if ((strcmp(argv[i], "--config") == 0) && ((i + 1) < argc)) {
            copy_str_bounded(srv.config_path, sizeof(srv.config_path), argv[++i]);
        } else if ((strcmp(argv[i], "--kring") == 0) && ((i + 1) < argc)) {
            const char *kr = argv[++i];
            if (srv.cli_kring_count < (size_t)SRV_MAX_CLI_KRINGEN) {
                copy_str_bounded(
                    srv.cli_kringen[srv.cli_kring_count],
                    (size_t)SRV_KRING_ARG_MAX,
                    kr
                );
                srv.cli_kring_count += 1U;
            }
        } else if ((strcmp(argv[i], "--bind") == 0) && ((i + 1) < argc)) {
            copy_str_bounded(srv.bind_ip, sizeof(srv.bind_ip), argv[++i]);
        } else if ((strcmp(argv[i], "--port") == 0) && ((i + 1) < argc)) {
            if (!parse_u16_arg(argv[++i], &srv.udp_ports[0].port) ||
                (srv.udp_ports[0].port == 0U)) {
                (void)fprintf(stderr, "Ongeldige --port\n");
                return 1;
            }
        } else if ((strcmp(argv[i], "--alt-port") == 0) && ((i + 1) < argc)) {
            if (!parse_u16_arg(argv[++i], &srv.udp_ports[1].port)) {
                (void)fprintf(stderr, "Ongeldige --alt-port\n");
                return 1;
            }
        } else if ((strcmp(argv[i], "--status-json") == 0) && ((i + 1) < argc)) {
            copy_str_bounded(srv.status_json_path, sizeof(srv.status_json_path), argv[++i]);
        } else {
            (void)fprintf(stderr, "Onbekende optie: %s\n", argv[i]);
            print_server_usage(argv[0]);
            return 1;
        }
    }

    if ((srv.config_path[0] == '\0') && (srv.cli_kring_count == 0U)) {
        copy_str_bounded(srv.config_path, sizeof(srv.config_path), "/etc/uhura/allowed_kringen.conf");
    }

    SbServerSecret32 cookie_secret = {0};
    if (!fill_csprng(cookie_secret.bytes, sizeof(cookie_secret.bytes))) {
        (void)fprintf(stderr, "Fout: kon OS CSPRNG niet lezen.\n");
        return 1;
    }

    srv.started_at = server_monotonic_us();
    SwitchboardEngine_init(&srv.engine, cookie_secret);
    memset(&cookie_secret, 0, sizeof(cookie_secret));

    const size_t num_kringen = reload_kringen_configuration(&srv);
    if (num_kringen == 0U) {
        (void)fprintf(
            stderr,
            "Fout: geen enkele Kring geladen (geef --kring <naam> of --config <pad> op).\n"
        );
        SwitchboardEngine_wipe(&srv.engine);
        return 1;
    }

    srv.epoll_fd.fd = epoll_create1(EPOLL_CLOEXEC);
    srv.udp_socks[0] = open_udp_server_socket(srv.bind_ip, srv.udp_ports[0]);
    if ((srv.epoll_fd.fd < 0) || (srv.udp_socks[0].fd < 0)) {
        (void)fprintf(
            stderr,
            "Fout: kon primaire UDP socket op %s:%u niet binden (poort al bezet door een ander proces?).\n",
            srv.bind_ip,
            (unsigned int)srv.udp_ports[0].port
        );
        if (srv.epoll_fd.fd >= 0) {
            (void)close(srv.epoll_fd.fd);
        }
        if (srv.udp_socks[0].fd >= 0) {
            (void)close(srv.udp_socks[0].fd);
        }
        SwitchboardEngine_wipe(&srv.engine);
        return 1;
    }

    if (srv.udp_ports[1].port > 0U) {
        srv.udp_socks[1] = open_udp_server_socket(srv.bind_ip, srv.udp_ports[1]);
        if (srv.udp_socks[1].fd < 0) {
            (void)fprintf(
                stderr,
                "Waarschuwing: kon --alt-port %u niet binden (tip: CAP_NET_BIND_SERVICE voor 443).\n",
                (unsigned int)srv.udp_ports[1].port
            );
        }
    }

    srv.timer_fd  = create_2s_timerfd();
    srv.signal_fd = create_server_signalfd();
    if ((srv.timer_fd.fd < 0) || (srv.signal_fd.fd < 0)) {
        (void)fprintf(stderr, "Fout: kon timerfd/signalfd niet aanmaken.\n");
        if (srv.timer_fd.fd >= 0) {
            (void)close(srv.timer_fd.fd);
        }
        if (srv.signal_fd.fd >= 0) {
            (void)close(srv.signal_fd.fd);
        }
        if (srv.udp_socks[1].fd >= 0) {
            (void)close(srv.udp_socks[1].fd);
        }
        (void)close(srv.udp_socks[0].fd);
        (void)close(srv.epoll_fd.fd);
        SwitchboardEngine_wipe(&srv.engine);
        return 1;
    }

    struct epoll_event ev = { .events = EPOLLIN, .data = { .u32 = EV_TAG_UDP_PRIMARY } };
    (void)epoll_ctl(srv.epoll_fd.fd, EPOLL_CTL_ADD, srv.udp_socks[0].fd, &ev);

    if (srv.udp_socks[1].fd >= 0) {
        ev.data.u32 = EV_TAG_UDP_ALT;
        (void)epoll_ctl(srv.epoll_fd.fd, EPOLL_CTL_ADD, srv.udp_socks[1].fd, &ev);
    }

    ev.data.u32 = EV_TAG_TIMER;
    (void)epoll_ctl(srv.epoll_fd.fd, EPOLL_CTL_ADD, srv.timer_fd.fd, &ev);

    ev.data.u32 = EV_TAG_SIGNAL;
    (void)epoll_ctl(srv.epoll_fd.fd, EPOLL_CTL_ADD, srv.signal_fd.fd, &ev);

    write_status_json_atomic(&srv, srv.started_at);

    (void)fprintf(
        stdout,
        "uhura-switchboard actief op %s:%u (alt:%u) — %zu Kring(en) geladen.\n",
        srv.bind_ip,
        (unsigned int)srv.udp_ports[0].port,
        (srv.udp_socks[1].fd >= 0) ? (unsigned int)srv.udp_ports[1].port : 0U,
        num_kringen
    );
    (void)fflush(stdout);

    bool running = true;
    while (running) {
        struct epoll_event events[8];
        const int nfds = epoll_wait(srv.epoll_fd.fd, events, 8, -1);
        if (nfds < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        const MonotonicTimeUs now = server_monotonic_us();

        for (int i = 0; i < nfds; ++i) {
            const uint32_t tag = events[i].data.u32;
            if (tag == EV_TAG_UDP_PRIMARY) {
                drain_udp_socket(&srv, 0U, now);
            } else if (tag == EV_TAG_UDP_ALT) {
                drain_udp_socket(&srv, 1U, now);
            } else if (tag == EV_TAG_TIMER) {
                uint64_t exp = 0ULL;
                (void)read(srv.timer_fd.fd, &exp, sizeof(exp));
                SwitchboardEngine_prune_expired(&srv.engine, now);
                write_status_json_atomic(&srv, now);
            } else if (tag == EV_TAG_SIGNAL) {
                for (size_t sg = 0U; sg < 8U; ++sg) {
                    struct signalfd_siginfo fdsi;
                    const ssize_t sr = read(srv.signal_fd.fd, &fdsi, sizeof(fdsi));
                    if (sr != (ssize_t)sizeof(fdsi)) {
                        break;
                    }
                    if (fdsi.ssi_signo == SIGHUP) {
                        const size_t reloaded = reload_kringen_configuration(&srv);
                        (void)fprintf(
                            stdout,
                            "SIGHUP: %zu Kring(en) actief na hot-reload.\n",
                            reloaded
                        );
                        (void)fflush(stdout);
                        write_status_json_atomic(&srv, now);
                    } else {
                        running = false;
                    }
                }
            }
        }
    }

    (void)close(srv.signal_fd.fd);
    (void)close(srv.timer_fd.fd);
    if (srv.udp_socks[1].fd >= 0) {
        (void)close(srv.udp_socks[1].fd);
    }
    (void)close(srv.udp_socks[0].fd);
    (void)close(srv.epoll_fd.fd);
    SwitchboardEngine_wipe(&srv.engine);
    return 0;
}
