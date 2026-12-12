#ifndef NN_HANDSHAKE_H
#define NN_HANDSHAKE_H

#include "nn3d/net.h"
#include "nn3d/packet.h"

enum {
    HANDSHAKE_BYTES = 36,
    HANDSHAKE_RETRY_MS = 100,
    HANDSHAKE_KEEPALIVE_MS = 500,
    HANDSHAKE_TIMEOUT_MS = 5000,
    HANDSHAKE_NOTICES = 3
};

typedef enum {
    HANDSHAKE_REQUEST = 1,
    HANDSHAKE_CHALLENGE,
    HANDSHAKE_RESPONSE,
    HANDSHAKE_CONNECTED,
    HANDSHAKE_KEEPALIVE,
    HANDSHAKE_DISCONNECT
} handshake_kind_t;

typedef struct {
    handshake_kind_t kind;
    packet_identity_t identity;
    uint64_t nonce;
    uint64_t issued_ms;
    uint64_t cookie;
} handshake_message_t;

/* Supply a deterministic, secret-keyed function over all arguments, scoped to this game
 * and build. Zero means failure. Use a stable transport handle bound to the source address.
 * The cookie checks return reachability. This protocol provides no encryption or user
 * authentication. The caller owns key management and the borrowed context. */
typedef uint64_t (*handshake_cookie_fn)(void *context, net_peer_t peer, uint64_t nonce,
                                        uint64_t issued_ms);
typedef struct {
    packet_identity_t game; /* Protocol and version, salt zero. */
    /* Deviation from static dispatch. Only the application knows its secret key and MAC. */
    handshake_cookie_fn cookie;
    void *context;
} handshake_server_t;

typedef enum {
    HANDSHAKE_IDLE = 0,
    HANDSHAKE_REQUESTING,
    HANDSHAKE_RESPONDING,
    HANDSHAKE_OPEN,
    HANDSHAKE_CLOSING,
    HANDSHAKE_CLOSED,
    HANDSHAKE_TIMED_OUT
} handshake_phase_t;

typedef struct {
    handshake_phase_t phase;
    packet_identity_t identity; /* Once OPEN pass this identity to packet_frame. */
    net_peer_t peer;
    uint64_t nonce;
    uint64_t issued_ms;
    uint64_t cookie;
    uint64_t heard_ms;
    uint64_t sent_ms;
    size_t notices;
    bool server;
    bool sent;
} handshake_t;

typedef enum {
    HANDSHAKE_OK = 0,      /* Accepted without a reply. */
    HANDSHAKE_REPLY,       /* out contains one complete control datagram. */
    HANDSHAKE_IGNORED,     /* Unexpected peer, stale request or inapplicable phase. */
    HANDSHAKE_ERR_ARG = -1,
    HANDSHAKE_ERR_FORMAT = -2,
    HANDSHAKE_ERR_COOKIE = -3,
    HANDSHAKE_ERR_SPACE = -4
} handshake_status_t;

typedef struct {
    packet_identity_t game;
    net_peer_t peer;
    uint64_t nonce;
} handshake_connect_t;

/* The payload remains borrowed until handshake_receive returns. */
typedef struct {
    net_peer_t peer;
    uint64_t now_ms;
    const uint8_t *data;
    size_t size;
} handshake_datagram_t;

/* One control datagram per stream. Pass the exact received size. A failed read leaves
 * message unchanged. Identity and peer checks belong to handshake_receive. */
handshake_status_t handshake_message(packet_stream_t *stream, handshake_message_t *message);

/* Use monotonic milliseconds throughout. Start a client with a fresh unpredictable nonzero
 * nonce and game.salt = 0. No allocations or teardown. Poll immediately for the request. */
handshake_status_t handshake_init(handshake_t *client, handshake_connect_t connect,
                                  uint64_t now_ms);

/* Route known peers to their own session. For all unknown peers, pass a shared zeroed
 * scratch session and server settings. Only a valid response changes the scratch session
 * to OPEN. Then move it into a peer slot and clear scratch. Pass NULL settings for clients.
 * Stateless admission starts above the carrier. UDP already reserves an address slot and
 * reports NET_CONNECTED before exposing the first datagram. This is a transport handle,
 * not an open session. Wait for OPEN before joining a player or accepting game traffic.
 * Bound and expire unadmitted transport slots separately. Use a fresh handle on reconnect.
 *
 * Send out only on HANDSHAKE_REPLY. An accepted CONNECTED, KEEPALIVE or DISCONNECT
 * returns HANDSHAKE_OK. Check phase after every call, even if no reply was produced.
 * Each incoming datagram permits at most one equal-sized reply. */
handshake_status_t handshake_receive(handshake_t *session, uint8_t out[HANDSHAKE_BYTES],
                                     const handshake_server_t *server,
                                     handshake_datagram_t datagram);

/* True if one outgoing datagram is ready. Poll may time out a silent session. */
bool handshake_poll(handshake_t *session, uint8_t out[HANDSHAKE_BYTES], uint64_t now_ms);

/* Call after successfully decoding a data frame, before delivering its payload. Only a
 * matching live session refreshes the timeout. Discard the payload if this returns false. */
bool handshake_activity(handshake_t *session, net_peer_t peer, packet_identity_t identity,
                        uint64_t now_ms);

/* Continue polling until CLOSED to send repeated notices. Cancels pending attempts locally. */
void handshake_disconnect(handshake_t *session);

#endif
