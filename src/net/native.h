#ifndef NN_NATIVE_H
#define NN_NATIVE_H

#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

#include "net_internal.h"
#include "ws.h"

enum {
    NATIVE_NO_FD = -1,
    NATIVE_HANDSHAKE_MS = 5000,
    NATIVE_IDLE_MS = 60000,
    NATIVE_TRANSMIT = WS_HEADER_BYTES + WS_FRAME_BYTES
};
typedef enum {
    SLOT_FREE,
    SLOT_CONNECTING,
    SLOT_UPGRADE,
    SLOT_OPEN,
    SLOT_CLOSING,
    SLOT_ENDED
} native_phase_t;
typedef struct {
    native_phase_t phase;
#ifdef NN3D_WSS
    struct native_tls *tls;
#endif
    int fd;
    struct sockaddr_storage address;
    socklen_t address_size;
    net_peer_t peer;
    uint64_t since;
    bool announced, close_received;
    char accept[WS_ACCEPT_CHARS + 1];
    size_t input_size, tx_offset, tx_size;
    uint8_t input[WS_HEADER_BYTES], tx[NATIVE_TRANSMIT];
    ws_message_t message;
} native_peer_t;
typedef struct {
    net_t base;
    int fd, random_fd;
    bool server;
    net_config_t config;
    native_peer_t peers[NET_MAX_PEERS];
    size_t cursor;
    net_event_t pending;
    bool has_pending;
} native_net_t;

#ifdef NN3D_WSS
/* Stage a verified TLS connection and its upgrade without waiting for the network. */
bool native_tls_start(native_net_t *net);
/* Advance DNS, TCP and TLS once. Only a verified connection enters SLOT_UPGRADE. */
void native_tls_poll(native_net_t *net, native_peer_t *peer);
/* Send pending bytes or receive into available space. False ends the connection. */
bool native_tls_send(native_peer_t *peer);
bool native_tls_receive(native_peer_t *peer);
/* Cancel pending work and release the connection, if present. */
void native_tls_destroy(struct native_tls *tls);
#endif

/* Monotonic milliseconds for carrier timeouts. */
uint64_t native_now(void);
/* Makes an fd nonblocking and disables SIGPIPE on platforms using a socket option. */
bool native_configure(int fd);
/* Checks whether a descriptor is ready without blocking. */
bool native_ready(int fd, short events);
/* Claims a bounded, per-address slot and assigns a fresh peer id. */
native_peer_t *native_claim(native_net_t *net, const struct sockaddr_storage *addr, socklen_t len);
/* Tests socket address equality including port when requested. */
bool native_equal(const struct sockaddr_storage *a, const struct sockaddr_storage *b, bool port);
/* Closes a slot and schedules its disconnect event if visible to the caller. */
void native_end(native_net_t *net, native_peer_t *peer);
/* Receives one UDP datagram or discovers a new UDP peer. */
net_status_t native_udp_poll(native_net_t *net, net_event_t *out);
/* Sends one UDP datagram without a userspace queue. */
net_status_t native_udp_send(native_net_t *net, native_peer_t *peer, const uint8_t *bytes,
                             size_t size);
/* Accepts one pending TCP client into the bounded pool. */
void native_accept(native_net_t *net);
/* Builds the native client's upgrade request while config strings are live. */
bool native_request(native_net_t *net, native_peer_t *peer);
/* Services one peer's TCP connection, upgrade and frames. */
net_status_t native_tcp_poll(native_net_t *net, native_peer_t *peer, net_event_t *event);
/* Send or buffer a borrowed frame on a required active peer. Return NET_DROPPED when busy
 * or NET_ERR_IO on failure. The network owns the peer. */
net_status_t native_frame(native_net_t *net, native_peer_t *peer, uint8_t opcode,
                          ws_span_t payload);

#endif /* NN_NATIVE_H */
