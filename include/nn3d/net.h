#ifndef NN_NET_H
#define NN_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    NET_DATAGRAM_BYTES = 1200,
    NET_MAX_PEERS = 16,
    NET_PER_ADDRESS = 4,
    NET_RATE_SCALE = 10000,
    NET_LOOP_PACKETS = 64
};

typedef enum {
    NET_OK = 0,
    NET_EMPTY,
    NET_DROPPED,
    NET_ERR_ARG,
    NET_ERR_PEER,
    NET_ERR_IO,
    NET_ERR_ALLOC,
    NET_ERR_UNSUPPORTED,
    NET_AGAIN
} net_status_t;
typedef enum { NET_CONNECTED, NET_DATAGRAM, NET_DISCONNECTED } net_event_kind_t;
typedef enum { NET_UDP, NET_WEBSOCKET } net_carrier_t;
typedef struct net net_t;
typedef struct {
    uint64_t id;
} net_peer_t;

/* A received datagram owns its bytes. Peer handles belong to the endpoint reporting them. */
typedef struct {
    net_event_kind_t kind;
    net_peer_t peer;
    size_t size;
    uint8_t bytes[NET_DATAGRAM_BYTES];
} net_event_t;

/* Rates are in parts per 10,000. Delay is the minimum latency. Jitter adds up to jitter_ms.
 * Reordered packets get reorder_ms additional delay. Advance either endpoint's shared clock. */
typedef struct {
    uint32_t seed, loss, duplicate, reorder;
    uint32_t delay_ms, jitter_ms, reorder_ms;
} net_loop_config_t;

/* Creates two owned endpoints on one seeded link. Destroy each endpoint separately. */
net_status_t net_loop_create(net_t *out_pair[2], const net_loop_config_t *config);

/* Advances a loopback link by elapsed_ms. Other carriers return NET_ERR_ARG. */
net_status_t net_loop_advance(net_t *net, uint32_t elapsed_ms);

/* NET_OK writes one event. NET_EMPTY means no event is ready. On NET_AGAIN the native UDP
 * receive budget was used. Poll again to continue draining, or defer to the next game tick.
 * A UDP server reports a connection on the first datagram and expires peers after inactivity. */
net_status_t net_poll(net_t *net, net_event_t *out);

/* Sends a binary datagram, including an empty one. NET_DROPPED means local backpressure.
 * Simulated network loss is invisible to the sender. Data is borrowed only during this call. */
net_status_t net_send(net_t *net, net_peer_t peer, const uint8_t *bytes, size_t size);

/* Starts a carrier disconnect. A local UDP disconnect forgets the address mapping. */
net_status_t net_disconnect(net_t *net, net_peer_t peer);

/* Releases one owned endpoint. NULL is harmless. */
void net_destroy(net_t *net);

/* True only for outbound WebSocket endpoints restricted to verified TLS. Wait for
 * NET_CONNECTED before sending. Listeners behind a proxy cannot attest to its TLS. */
bool net_is_wss(const net_t *net);

/* TCP servers speak plain ws. Terminate TLS at a reverse proxy for HTTPS pages.
 * A server borrows its exact Origin allowlist for its lifetime. A native WebSocket client
 * sends origin. Browsers supply their own Origin and use secure=true for wss.
 * Host is a DNS name or unbracketed IP literal. Port zero requests an ephemeral listen port. */
typedef struct {
    net_carrier_t carrier;
    const char *host;
    uint16_t port;
    const char *const *origins;
    size_t origin_count;
    const char *origin;
    bool secure;
    /* Listener limit per source IP. Zero selects NET_PER_ADDRESS. Maximum is NET_MAX_PEERS. */
    size_t max_peers_per_address;
    const char *ca_file; /* Optional native WSS trust bundle. NULL uses system trust. */
} net_config_t;

/* Opens a native listener, returning the actual bound port. Browser builds are client-only. */
net_status_t net_listen(net_t **out, uint16_t *out_port, const net_config_t *config);

/* Starts an outbound connection. Poll for CONNECTED or DISCONNECTED. Native WSS needs
 * NN3D_WSS and uses asynchronous DNS. Native plain WS and UDP resolve synchronously. */
net_status_t net_connect(net_t **out, const net_config_t *config);

#endif
