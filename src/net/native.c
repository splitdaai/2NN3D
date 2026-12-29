/* native.c: POSIX endpoint ownership, address resolution and peer lifecycle. */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "generation.h"
#include "native.h"

/* Opens a matching address returned by the POSIX resolver. */
static bool native_open(native_net_t *net, const net_config_t *config, uint16_t *port);
/* Tries one resolved address and takes ownership of a successful descriptor. */
static bool native_address(native_net_t *net, const struct addrinfo *address);
/* Binds the listener, allowing a TCP server to restart while closed connections expire. */
static bool native_bind_listener(int fd, const struct addrinfo *address);
/* Creates a fixed-capacity endpoint and releases all resources on setup failure. */
static net_status_t native_create(net_t **out, uint16_t *port, const net_config_t *config);
/* Check whether this build supports the requested secure transport and direction. */
static bool native_secure(net_carrier_t carrier, bool server);
/* Scans peers round-robin before polling the shared UDP descriptor. */
static net_status_t native_poll(net_t *base, net_event_t *out);
/* Services lifetime notifications, timeouts and one TCP peer. */
static net_status_t native_service(native_net_t *net, native_peer_t *peer, net_event_t *out);
/* Resolves a live handle to its current slot. */
static native_peer_t *native_find(native_net_t *net, net_peer_t peer);
/* Sends through a connected peer. */
static net_status_t native_send(net_t *base, net_peer_t peer, const uint8_t *bytes, size_t size);
/* Begins the close handshake or releases a UDP peer. */
static net_status_t native_disconnect(net_t *base, net_peer_t peer);
/* Closes owned descriptors and releases the endpoint. */
static void native_destroy(net_t *base);

static const net_ops_t NATIVE_OPS = {native_poll, native_send, native_disconnect, native_destroy};

net_status_t net_listen(net_t **out, uint16_t *out_port, const net_config_t *config)
{
    if (out_port == NULL)
        return NET_ERR_ARG;
    return native_create(out, out_port, config);
}

net_status_t net_connect(net_t **out, const net_config_t *config)
{
    if (config == NULL || config->port == 0 || config->host == NULL)
        return NET_ERR_ARG;
    return native_create(out, NULL, config);
}

uint64_t native_now(void)
{
    const uint64_t ms_per_sec = 1000;
    const uint64_t ns_per_ms = 1000000;
    struct timespec time = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * ms_per_sec + (uint64_t)time.tv_nsec / ns_per_ms;
}

bool native_configure(int fd)
{
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0)
        return false;
#endif
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
           fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

bool native_ready(int fd, short events)
{
    struct pollfd descriptor = {.fd = fd, .events = events};
    return poll(&descriptor, 1, 0) > 0;
}

bool native_equal(const struct sockaddr_storage *a, const struct sockaddr_storage *b, bool port)
{
    if (a->ss_family != b->ss_family)
        return false;
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)a;
        const struct sockaddr_in *y = (const struct sockaddr_in *)b;
        return x->sin_addr.s_addr == y->sin_addr.s_addr && (!port || x->sin_port == y->sin_port);
    }
    const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)a;
    const struct sockaddr_in6 *y = (const struct sockaddr_in6 *)b;
    return memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) == 0 &&
           x->sin6_scope_id == y->sin6_scope_id && (!port || x->sin6_port == y->sin6_port);
}

native_peer_t *native_claim(native_net_t *net, const struct sockaddr_storage *addr, socklen_t len)
{
    native_peer_t *slot = NULL;
    size_t same = 0;
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        native_peer_t *p = &net->peers[i];
        if (p->phase == SLOT_FREE)
            slot = p;
        else if (native_equal(&p->address, addr, false))
            same++;
    }
    if (slot == NULL || same >= net->config.max_peers_per_address)
        return NULL;
    *slot = (native_peer_t){.address = *addr,
                            .address_size = len,
                            .fd = NATIVE_NO_FD,
                            .peer = {nn_issue_generation()},
                            .since = native_now()};
    return slot->peer.id == 0 ? NULL : slot;
}

void native_end(native_net_t *net, native_peer_t *peer)
{
#ifdef NN3D_WSS
    native_tls_destroy(peer->tls);
    peer->tls = NULL;
#endif
    if (net->has_pending && net->pending.peer.id == peer->peer.id)
        net->has_pending = false;
    if (peer->fd >= 0)
        close(peer->fd);
    peer->fd = NATIVE_NO_FD;
    peer->phase = peer->announced || !net->server ? SLOT_ENDED : SLOT_FREE;
}

static bool native_secure(net_carrier_t carrier, bool server)
{
#ifdef NN3D_WSS
    return !server && carrier == NET_WEBSOCKET;
#else
    (void)carrier;
    (void)server;
    return false;
#endif
}

static net_status_t native_create(net_t **out, uint16_t *port, const net_config_t *config)
{
    if (out == NULL || config == NULL ||
        (config->carrier != NET_UDP && config->carrier != NET_WEBSOCKET))
        return NET_ERR_ARG;
    *out = NULL;
    if (port != NULL && config->max_peers_per_address > NET_MAX_PEERS)
        return NET_ERR_ARG;
    if (config->secure && !native_secure(config->carrier, port != NULL))
        return NET_ERR_UNSUPPORTED;
    if (port != NULL && config->carrier == NET_WEBSOCKET) {
        if (config->origins == NULL || config->origin_count == 0)
            return NET_ERR_ARG;
        for (size_t i = 0; i < config->origin_count; i++) {
            if (config->origins[i] == NULL)
                return NET_ERR_ARG;
        }
    }
    native_net_t *net = calloc(1, sizeof(*net));
    if (net == NULL)
        return NET_ERR_ALLOC;
    net->base.ops = &NATIVE_OPS;
    net->base.wss = config->secure;
    net->fd = NATIVE_NO_FD;
    net->random_fd = NATIVE_NO_FD;
    net->server = port != NULL;
    net->config = *config;
    if (net->config.max_peers_per_address == 0)
        net->config.max_peers_per_address = NET_PER_ADDRESS;
    if (!net->server && config->carrier == NET_WEBSOCKET)
        net->random_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (!native_open(net, config, port)) {
        native_destroy(&net->base);
        return NET_ERR_IO;
    }
    *out = &net->base;
    return NET_OK;
}

static bool native_open(native_net_t *net, const net_config_t *config, uint16_t *port)
{
#ifdef NN3D_WSS
    if (config->secure)
        return native_tls_start(net);
#endif
    struct addrinfo hints = {.ai_family = AF_UNSPEC,
                             .ai_socktype = config->carrier == NET_UDP ? SOCK_DGRAM : SOCK_STREAM,
                             .ai_flags = net->server ? AI_PASSIVE : 0};
    char service[sizeof("65535")];
    (void)snprintf(service, sizeof(service), "%u", (unsigned)config->port);
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(config->host, service, &hints, &addresses) != 0)
        return false;
    bool opened = false;
    for (struct addrinfo *a = addresses; a != NULL && !opened; a = a->ai_next)
        opened = native_address(net, a);
    freeaddrinfo(addresses);
    if (!opened || port == NULL)
        return opened;
    struct sockaddr_storage local = {0};
    socklen_t len = sizeof(local);
    if (getsockname(net->fd, (struct sockaddr *)&local, &len) != 0)
        return false;
    *port = local.ss_family == AF_INET ? ntohs(((struct sockaddr_in *)&local)->sin_port)
                                       : ntohs(((struct sockaddr_in6 *)&local)->sin6_port);
    return true;
}

static bool native_address(native_net_t *net, const struct addrinfo *address)
{
    int fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    if (fd < 0)
        return false;
    bool ok = native_configure(fd);
    if (ok && net->server) {
        ok = native_bind_listener(fd, address);
    } else if (ok) {
        ok = connect(fd, address->ai_addr, address->ai_addrlen) == 0 || errno == EINPROGRESS;
    }
    if (!ok) {
        close(fd);
        return false;
    }
    if (net->server || net->config.carrier == NET_UDP)
        net->fd = fd;
    if (net->server)
        return true;
    struct sockaddr_storage remote = {0};
    memcpy(&remote, address->ai_addr, address->ai_addrlen);
    native_peer_t *peer = native_claim(net, &remote, address->ai_addrlen);
    if (peer == NULL) {
        close(fd);
        net->fd = NATIVE_NO_FD;
        return false;
    }
    peer->phase = SLOT_OPEN;
    if (net->config.carrier == NET_WEBSOCKET) {
        peer->fd = fd;
        peer->phase = SLOT_CONNECTING;
        if (!native_request(net, peer)) {
            native_end(net, peer);
            peer->phase = SLOT_FREE;
            return false;
        }
    }
    return true;
}

static bool native_bind_listener(int fd, const struct addrinfo *address)
{
    assert(fd >= 0 && address != NULL);
    bool stream = address->ai_socktype == SOCK_STREAM;
    if (stream) {
        const int enabled = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) != 0)
            return false;
    }
    if (bind(fd, address->ai_addr, address->ai_addrlen) != 0)
        return false;
    return !stream || listen(fd, NET_MAX_PEERS) == 0;
}

static net_status_t native_poll(net_t *base, net_event_t *out)
{
    native_net_t *net = (native_net_t *)base;
    if (net->has_pending) {
        net->has_pending = false;
        *out = net->pending;
        return NET_OK;
    }
    if (net->server && net->config.carrier == NET_WEBSOCKET)
        native_accept(net);
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        native_peer_t *peer = &net->peers[net->cursor];
        net->cursor = (net->cursor + 1) % NET_MAX_PEERS;
        net_status_t status = native_service(net, peer, out);
        if (status != NET_EMPTY)
            return status;
    }
    return net->config.carrier == NET_UDP ? native_udp_poll(net, out) : NET_EMPTY;
}

static net_status_t native_service(native_net_t *net, native_peer_t *peer, net_event_t *out)
{
    if (peer->phase == SLOT_FREE)
        return NET_EMPTY;
    if (peer->phase == SLOT_ENDED) {
        *out = (net_event_t){.kind = NET_DISCONNECTED, .peer = peer->peer};
        peer->phase = SLOT_FREE;
        return NET_OK;
    }
    if (peer->phase == SLOT_OPEN && !peer->announced) {
        peer->announced = true;
        *out = (net_event_t){.kind = NET_CONNECTED, .peer = peer->peer};
        return NET_OK;
    }
    if (net->config.carrier == NET_WEBSOCKET)
        return native_tcp_poll(net, peer, out);
    if (net->server && native_now() - peer->since >= NATIVE_IDLE_MS)
        native_end(net, peer);
    return NET_EMPTY;
}

static native_peer_t *native_find(native_net_t *net, net_peer_t peer)
{
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        if (net->peers[i].phase == SLOT_OPEN && net->peers[i].peer.id == peer.id)
            return &net->peers[i];
    }
    return NULL;
}

static net_status_t native_send(net_t *base, net_peer_t peer, const uint8_t *bytes, size_t size)
{
    assert(base != NULL);
    native_net_t *net = (native_net_t *)base;
    native_peer_t *slot = native_find(net, peer);
    if (slot == NULL)
        return NET_ERR_PEER;
    if (net->config.carrier == NET_UDP)
        return native_udp_send(net, slot, bytes, size);
    ws_span_t payload = {.bytes = bytes, .size = size};
    return native_frame(net, slot, WS_BINARY, payload);
}

static net_status_t native_disconnect(net_t *base, net_peer_t peer)
{
    assert(base != NULL);
    native_net_t *net = (native_net_t *)base;
    native_peer_t *slot = native_find(net, peer);
    if (slot == NULL)
        return NET_ERR_PEER;
    if (net->config.carrier == NET_UDP) {
        native_end(net, slot);
        return NET_OK;
    }
    net_status_t status = native_frame(net, slot, WS_CLOSE, (ws_span_t){0});
    if (status == NET_OK) {
        slot->phase = SLOT_CLOSING;
        slot->since = native_now();
    }
    return status;
}

static void native_destroy(net_t *base)
{
    native_net_t *net = (native_net_t *)base;
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
#ifdef NN3D_WSS
        native_tls_destroy(net->peers[i].tls);
#endif
        if (net->peers[i].phase != SLOT_FREE && net->peers[i].fd >= 0)
            close(net->peers[i].fd);
    }
    if (net->fd >= 0)
        close(net->fd);
    if (net->random_fd >= 0)
        close(net->random_fd);
    free(net);
}
