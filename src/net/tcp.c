/* tcp.c: nonblocking WebSocket upgrade, partial writes and per-peer frame servicing. */

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "native.h"

#ifdef MSG_NOSIGNAL
#define NATIVE_SEND_FLAGS MSG_NOSIGNAL
#else
#define NATIVE_SEND_FLAGS 0
#endif

/* Flushes as much of the bounded output as the socket will take. */
static bool tcp_flush(native_peer_t *peer);
/* Advance the pending connection without waiting for network activity. */
static void tcp_connect(native_net_t *net, native_peer_t *peer);
/* Receives a single chunk into remaining input space. */
static bool tcp_receive(native_peer_t *peer);
/* Verifies an upgrade and queues the server response if needed. */
static bool tcp_upgrade(native_net_t *net, native_peer_t *peer);
/* Removes only bytes belonging to the current HTTP header or frame. */
static void tcp_consume(native_peer_t *peer, size_t count);
/* Processes one buffered frame and emits at most one game event. */
static net_status_t tcp_decode(native_net_t *net, native_peer_t *peer, net_event_t *out);
/* Reads a fresh client nonce or frame mask from the OS. */
static bool tcp_random(native_net_t *net, uint8_t *out, size_t size);

void native_accept(native_net_t *net)
{
    if (!native_ready(net->fd, POLLIN))
        return;
    struct sockaddr_storage address = {0};
    socklen_t len = sizeof(address);
    int fd = accept(net->fd, (struct sockaddr *)&address, &len);
    if (fd < 0)
        return;
    native_peer_t *peer = native_configure(fd) ? native_claim(net, &address, len) : NULL;
    if (peer == NULL) {
        close(fd);
        return;
    }
    peer->phase = SLOT_UPGRADE;
    peer->fd = fd;
}

bool native_request(native_net_t *net, native_peer_t *peer)
{
    const char *origin = net->config.origin;
    const char *host = net->config.host;
    if (origin == NULL || strpbrk(origin, " \t\r\n") || strpbrk(host, " \t\r\n"))
        return false;
    uint8_t nonce[WS_NONCE_BYTES];
    if (!tcp_random(net, nonce, sizeof(nonce)))
        return false;
    char key[WS_KEY_CHARS + 1];
    ws_base64(key, nonce, sizeof(nonce));
    ws_accept_key(peer->accept, key);
    bool ipv6 = strchr(host, ':') != NULL;
    int count = snprintf(
        (char *)peer->tx, WS_HEADER_BYTES,
        "GET / HTTP/1.1\r\nHost: %s%s%s:%u\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Origin: %s\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n\r\n",
        ipv6 ? "[" : "", host, ipv6 ? "]" : "", (unsigned)net->config.port, origin, key);
    if (count < 0 || count >= WS_HEADER_BYTES)
        return false;
    peer->tx_size = (size_t)count;
    return true;
}

static void tcp_connect(native_net_t *net, native_peer_t *peer)
{
    assert(net && peer && peer->phase == SLOT_CONNECTING);
#ifdef NN3D_WSS
    if (peer->tls) {
        native_tls_poll(net, peer);
        return;
    }
#endif
    if (!native_ready(peer->fd, POLLOUT))
        return;
    int error = 0;
    socklen_t size = sizeof(error);
    if (getsockopt(peer->fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0)
        native_end(net, peer);
    else
        peer->phase = SLOT_UPGRADE;
}

net_status_t native_tcp_poll(native_net_t *net, native_peer_t *peer, net_event_t *event)
{
    if (peer->phase != SLOT_OPEN && native_now() - peer->since >= NATIVE_HANDSHAKE_MS) {
        native_end(net, peer);
        return NET_EMPTY;
    }
    if (peer->phase == SLOT_CONNECTING) {
        tcp_connect(net, peer);
        if (peer->phase != SLOT_UPGRADE)
            return NET_EMPTY;
    }
    if (!tcp_flush(peer) || (peer->close_received && peer->tx_size == 0)) {
        native_end(net, peer);
        return NET_EMPTY;
    }
    if (peer->close_received)
        return NET_EMPTY;
    if (peer->phase != SLOT_UPGRADE && peer->input_size != 0) {
        size_t before = peer->input_size;
        net_status_t status = tcp_decode(net, peer, event);
        if (peer->phase == SLOT_ENDED || peer->phase == SLOT_FREE || before != peer->input_size)
            return status;
    }
    if (!tcp_receive(peer)) {
        native_end(net, peer);
        return NET_EMPTY;
    }
    if (peer->phase == SLOT_UPGRADE) {
        if (!tcp_upgrade(net, peer))
            native_end(net, peer);
        return NET_EMPTY;
    }
    return tcp_decode(net, peer, event);
}

net_status_t native_frame(native_net_t *net, native_peer_t *peer, uint8_t opcode,
                          ws_span_t payload)
{
    assert(net && peer);
    assert(payload.size <= NET_DATAGRAM_BYTES);
    bool flushed = tcp_flush(peer);
    if (!flushed) {
        native_end(net, peer);
        return NET_ERR_IO;
    }
    if (peer->tx_size != 0 && opcode == WS_BINARY)
        return NET_DROPPED;
    size_t pending = peer->tx_size - peer->tx_offset;
    if (sizeof(peer->tx) - pending < payload.size + WS_FRAME_HEADER)
        return NET_DROPPED;
    uint8_t mask[WS_MASK_BYTES] = {0};
    if (!net->server) {
        bool ready = tcp_random(net, mask, sizeof(mask));
        if (!ready)
            return NET_ERR_IO;
    }
    memmove(peer->tx, peer->tx + peer->tx_offset, pending);
    peer->tx_offset = 0;
    const uint8_t *key = net->server ? NULL : mask;
    peer->tx_size = pending + ws_write(peer->tx + pending, opcode, payload, key);
    flushed = tcp_flush(peer);
    if (flushed)
        return NET_OK;
    native_end(net, peer);
    return NET_ERR_IO;
}

static bool tcp_flush(native_peer_t *peer)
{
#ifdef NN3D_WSS
    if (peer->tls)
        return native_tls_send(peer);
#endif
    if (peer->tx_size == 0 || !native_ready(peer->fd, POLLOUT))
        return true;
    ssize_t count = send(peer->fd, peer->tx + peer->tx_offset, peer->tx_size - peer->tx_offset,
                         NATIVE_SEND_FLAGS);
    if (count < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    peer->tx_offset += (size_t)count;
    if (peer->tx_offset == peer->tx_size) {
        peer->tx_size = 0;
        peer->tx_offset = 0;
    }
    return true;
}

static bool tcp_receive(native_peer_t *peer)
{
    size_t space = sizeof(peer->input) - peer->input_size;
    if (space == 0)
        return false;
#ifdef NN3D_WSS
    if (peer->tls)
        return native_tls_receive(peer);
#endif
    if (!native_ready(peer->fd, POLLIN))
        return true;
    ssize_t count = recv(peer->fd, peer->input + peer->input_size, space, 0);
    if (count < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    peer->input_size += (size_t)count;
    return count != 0;
}

static bool tcp_upgrade(native_net_t *net, native_peer_t *peer)
{
    assert(net && peer);
    assert(peer->phase == SLOT_UPGRADE);
    size_t used = 0;
    ws_span_t input = {.bytes = peer->input, .size = peer->input_size};
    ws_status_t status = net->server ? ws_request(peer->accept, &used, input, &net->config)
                                     : ws_response(&used, input, peer->accept);
    if (status != WS_READY)
        return status == WS_MORE;
    if (net->server) {
        int count = snprintf(
            (char *)peer->tx, sizeof(peer->tx),
            "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: %s\r\n\r\n",
            peer->accept);
        if (count < 0 || (size_t)count >= sizeof(peer->tx))
            return false;
        peer->tx_size = (size_t)count;
    }
    tcp_consume(peer, used);
    peer->phase = SLOT_OPEN;
    return tcp_flush(peer);
}

static void tcp_consume(native_peer_t *peer, size_t count)
{
    assert(count <= peer->input_size);
    peer->input_size -= count;
    memmove(peer->input, peer->input + count, peer->input_size);
}

static net_status_t tcp_decode(native_net_t *net, native_peer_t *peer, net_event_t *out)
{
    assert(net && peer && out);
    assert(peer->input_size <= sizeof(peer->input));
    ws_result_t result = {0};
    ws_span_t input = {.bytes = peer->input, .size = peer->input_size};
    ws_status_t status = ws_frame(&peer->message, &result, input, net->server);
    if (status == WS_INVALID)
        native_end(net, peer);
    if (status != WS_READY)
        return NET_EMPTY;
    tcp_consume(peer, result.consumed);
    bool echo_close = result.opcode == WS_CLOSE && peer->phase != SLOT_CLOSING;
    if (echo_close || result.opcode == WS_PING) {
        uint8_t opcode = echo_close ? WS_CLOSE : WS_PONG;
        ws_span_t payload = {.bytes = result.bytes, .size = result.size};
        net_status_t sent = native_frame(net, peer, opcode, payload);
        if (sent != NET_OK) {
            native_end(net, peer);
            return NET_EMPTY;
        }
    }
    if (result.opcode == WS_CLOSE) {
        peer->close_received = true;
        peer->phase = SLOT_CLOSING;
        peer->since = native_now();
    }
    if (result.message && peer->phase == SLOT_OPEN) {
        *out = (net_event_t){.kind = NET_DATAGRAM, .peer = peer->peer, .size = peer->message.size};
        memcpy(out->bytes, peer->message.bytes, out->size);
        return NET_OK;
    }
    return NET_EMPTY;
}

static bool tcp_random(native_net_t *net, uint8_t *out, size_t size)
{
    return net->random_fd >= 0 && read(net->random_fd, out, size) == (ssize_t)size;
}
