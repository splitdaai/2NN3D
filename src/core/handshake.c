/* Stateless admission followed by a fixed-size session at each end. */
#include <assert.h>

#include "nn3d/handshake.h"
#include "packet_stream.h"

enum {
    CONTROL_TAG = 0xC1
};

_Static_assert(HANDSHAKE_BYTES <= sizeof(((net_event_t *)0)->bytes), "One frame per datagram");

/* Peer and arrival time are properties of the transport, never supplied by the payload. */
typedef struct {
    net_peer_t peer;
    uint64_t now_ms;
    handshake_message_t message;
} handshake_arrival_t;

/* Transfer fixed-width fields in wire order using a private message copy. */
static bool handshake_fields(packet_stream_t *stream, handshake_message_t *wire);

/* Transfer a 64-bit field low word first. */
static bool handshake_wide(packet_stream_t *stream, uint64_t *value);

/* Fold the cookie into the nonzero packet identity salt. */
static uint32_t handshake_salt(uint64_t cookie);

/* Validate required and reserved fields for each kind. */
static bool handshake_is_canonical(const handshake_message_t *message);

/* Compare protocol and build before considering a session salt. */
static bool handshake_is_same_game(packet_identity_t a, packet_identity_t b);

/* Build a complete control datagram from the session fields. */
static handshake_status_t handshake_emit(const handshake_t *session, uint8_t *out,
                                          handshake_kind_t kind);

/* Start the next retry interval after a successful send. */
static void handshake_sent(handshake_t *session, uint64_t now_ms);

/* Admit an unknown address only after the challenge echo succeeds. */
static handshake_status_t handshake_admit(handshake_t *session, uint8_t *out,
                                           const handshake_server_t *server,
                                           const handshake_arrival_t *arrival);

/* Expire a stale attempt or session. Return true if this tick can still use it. */
static bool handshake_check_timeout(handshake_t *session, uint64_t now_ms);

/* Keep the first challenge when retries produce several offers. */
static handshake_status_t handshake_client(handshake_t *session, uint8_t *out,
                                            const handshake_arrival_t *arrival);

/* Reissue a lost confirmation without extending the lifetime on unsalted traffic. */
static handshake_status_t handshake_refresh(handshake_t *session, uint8_t *out,
                                             const handshake_arrival_t *arrival);

handshake_status_t handshake_message(packet_stream_t *stream, handshake_message_t *message)
{
    if (message == NULL || !packet_is_valid_stream(stream) || stream->position)
        return HANDSHAKE_ERR_ARG;
    bool reading = stream->mode == PACKET_READ;
    if (reading && stream->limit != HANDSHAKE_BYTES * PACKET_BYTE_BITS)
        return HANDSHAKE_ERR_FORMAT;
    if (!reading && stream->limit < HANDSHAKE_BYTES * PACKET_BYTE_BITS)
        return HANDSHAKE_ERR_SPACE;
    handshake_message_t wire = reading ? (handshake_message_t){0} : *message;
    bool complete = handshake_fields(stream, &wire);
    if (!complete || !handshake_is_canonical(&wire))
        return HANDSHAKE_ERR_FORMAT;
    if (reading)
        *message = wire;
    return HANDSHAKE_OK;
}

handshake_status_t handshake_init(handshake_t *client, handshake_connect_t connect,
                                  uint64_t now_ms)
{
    if (client == NULL || !connect.peer.id || !connect.nonce || connect.game.salt)
        return HANDSHAKE_ERR_ARG;
    *client = (handshake_t){
        .phase = HANDSHAKE_REQUESTING, .identity = connect.game, .peer = connect.peer,
        .nonce = connect.nonce, .heard_ms = now_ms
    };
    return HANDSHAKE_OK;
}

handshake_status_t handshake_receive(handshake_t *session, uint8_t out[HANDSHAKE_BYTES],
                                     const handshake_server_t *server,
                                     handshake_datagram_t datagram)
{
    if (session == NULL || out == NULL || !datagram.peer.id || datagram.data == NULL)
        return HANDSHAKE_ERR_ARG;
    handshake_arrival_t arrival = {.peer = datagram.peer, .now_ms = datagram.now_ms};
    packet_stream_t stream = packet_reader(datagram.data, datagram.size);
    handshake_status_t status = handshake_message(&stream, &arrival.message);
    if (status != HANDSHAKE_OK)
        return status;
    if (session->phase == HANDSHAKE_IDLE)
        return handshake_admit(session, out, server, &arrival);
    const handshake_message_t *message = &arrival.message;
    if (arrival.peer.id != session->peer.id || session->nonce != message->nonce ||
        !handshake_is_same_game(session->identity, message->identity))
        return HANDSHAKE_IGNORED;
    bool active = handshake_check_timeout(session, arrival.now_ms);
    if (!active)
        return HANDSHAKE_IGNORED;
    if (session->phase == HANDSHAKE_OPEN)
        return handshake_refresh(session, out, &arrival);
    return handshake_client(session, out, &arrival);
}

bool handshake_poll(handshake_t *session, uint8_t out[HANDSHAKE_BYTES], uint64_t now_ms)
{
    if (session == NULL || out == NULL || (session->sent && now_ms < session->sent_ms))
        return false;
    if (session->phase != HANDSHAKE_CLOSING) {
        bool active = handshake_check_timeout(session, now_ms);
        if (!active)
            return false;
    }
    uint64_t interval = session->phase == HANDSHAKE_OPEN ? HANDSHAKE_KEEPALIVE_MS
                                                         : HANDSHAKE_RETRY_MS;
    if (session->sent && now_ms - session->sent_ms < interval)
        return false;
    handshake_kind_t kind = HANDSHAKE_REQUEST;
    switch (session->phase) {
    case HANDSHAKE_REQUESTING:
        break;
    case HANDSHAKE_RESPONDING:
        kind = HANDSHAKE_RESPONSE;
        break;
    case HANDSHAKE_OPEN:
        kind = HANDSHAKE_KEEPALIVE;
        break;
    case HANDSHAKE_CLOSING:
        kind = HANDSHAKE_DISCONNECT;
        break;
    default:
        return false;
    }
    handshake_status_t status = handshake_emit(session, out, kind);
    if (status != HANDSHAKE_REPLY)
        return false;
    handshake_sent(session, now_ms);
    if (kind == HANDSHAKE_DISCONNECT) {
        ++session->notices;
        if (session->notices == HANDSHAKE_NOTICES)
            session->phase = HANDSHAKE_CLOSED;
    }
    return true;
}

bool handshake_activity(handshake_t *session, net_peer_t peer, packet_identity_t identity,
                        uint64_t now_ms)
{
    if (!session || session->phase != HANDSHAKE_OPEN || session->peer.id != peer.id ||
        !handshake_is_same_game(session->identity, identity) ||
        session->identity.salt != identity.salt)
        return false;
    bool active = handshake_check_timeout(session, now_ms);
    if (!active)
        return false;
    session->heard_ms = now_ms;
    return true;
}

void handshake_disconnect(handshake_t *session)
{
    if (!session)
        return;
    if (session->phase == HANDSHAKE_OPEN) {
        session->phase = HANDSHAKE_CLOSING;
        session->sent = false;
    } else if (session->phase == HANDSHAKE_REQUESTING || session->phase == HANDSHAKE_RESPONDING) {
        session->phase = HANDSHAKE_CLOSED;
    }
}

static bool handshake_fields(packet_stream_t *stream, handshake_message_t *wire)
{
    assert(packet_is_valid_stream(stream) && wire);
    assert(stream->position == 0 && stream->limit >= HANDSHAKE_BYTES * PACKET_BYTE_BITS);
    uint32_t tag = CONTROL_TAG;
    uint32_t kind = (uint32_t)wire->kind;
    uint32_t version = wire->identity.version;
    /* The tag occupies the same byte as packet_frame's boolean ack flag. */
    if (packet_bits(stream, &wire->identity.protocol, PACKET_WORD_BITS) != PACKET_OK ||
        !handshake_wide(stream, &wire->nonce) ||
        packet_bits(stream, &tag, PACKET_BYTE_BITS) != PACKET_OK || tag != CONTROL_TAG ||
        packet_bits(stream, &kind, PACKET_BYTE_BITS) != PACKET_OK ||
        packet_bits(stream, &version, PACKET_SHORT_BITS) != PACKET_OK ||
        packet_bits(stream, &wire->identity.salt, PACKET_WORD_BITS) != PACKET_OK ||
        !handshake_wide(stream, &wire->issued_ms) || !handshake_wide(stream, &wire->cookie))
        return false;
    wire->kind = (handshake_kind_t)kind;
    wire->identity.version = (uint16_t)version;
    return true;
}

static bool handshake_wide(packet_stream_t *stream, uint64_t *value)
{
    assert(stream != NULL && value != NULL);
    uint32_t low = (uint32_t)*value;
    uint32_t high = (uint32_t)(*value >> PACKET_WORD_BITS);
    if (packet_bits(stream, &low, PACKET_WORD_BITS) != PACKET_OK ||
        packet_bits(stream, &high, PACKET_WORD_BITS) != PACKET_OK)
        return false;
    *value = low | ((uint64_t)high << PACKET_WORD_BITS);
    return true;
}

static uint32_t handshake_salt(uint64_t cookie)
{
    uint32_t salt = (uint32_t)(cookie ^ (cookie >> PACKET_WORD_BITS));
    return salt ? salt : 1;
}

static bool handshake_is_canonical(const handshake_message_t *message)
{
    assert(message != NULL);
    if (!message->nonce)
        return false;
    uint32_t salt = message->identity.salt;
    switch (message->kind) {
    case HANDSHAKE_REQUEST:
        return !salt && !message->cookie && !message->issued_ms;
    case HANDSHAKE_CHALLENGE:
        /* fallthrough */
    case HANDSHAKE_RESPONSE:
        return !salt && message->cookie;
    case HANDSHAKE_CONNECTED:
        return message->cookie && salt == handshake_salt(message->cookie);
    case HANDSHAKE_KEEPALIVE:
        /* fallthrough */
    case HANDSHAKE_DISCONNECT:
        return salt && !message->cookie && !message->issued_ms;
    default:
        return false;
    }
}

static bool handshake_is_same_game(packet_identity_t a, packet_identity_t b)
{
    return a.protocol == b.protocol && a.version == b.version;
}

static handshake_status_t handshake_emit(const handshake_t *session, uint8_t *out,
                                          handshake_kind_t kind)
{
    assert(session != NULL && out != NULL);
    handshake_message_t message = {
        .identity = session->identity, .kind = kind, .nonce = session->nonce
    };
    if (kind == HANDSHAKE_CHALLENGE || kind == HANDSHAKE_RESPONSE ||
        kind == HANDSHAKE_CONNECTED) {
        message.issued_ms = session->issued_ms;
        message.cookie = session->cookie;
    }
    packet_stream_t stream = packet_writer(out, HANDSHAKE_BYTES);
    handshake_status_t status = handshake_message(&stream, &message);
    return status == HANDSHAKE_OK ? HANDSHAKE_REPLY : status;
}

static void handshake_sent(handshake_t *session, uint64_t now_ms)
{
    assert(session != NULL);
    session->sent_ms = now_ms;
    session->sent = true;
}

static handshake_status_t handshake_admit(handshake_t *session, uint8_t *out,
                                           const handshake_server_t *server,
                                           const handshake_arrival_t *arrival)
{
    assert(session != NULL && session->phase == HANDSHAKE_IDLE);
    assert(out != NULL && arrival != NULL);
    if (server == NULL || server->cookie == NULL || server->game.salt)
        return HANDSHAKE_ERR_ARG;
    const handshake_message_t *message = &arrival->message;
    if (!handshake_is_same_game(server->game, message->identity))
        return HANDSHAKE_IGNORED;
    bool request = message->kind == HANDSHAKE_REQUEST;
    uint64_t now_ms = arrival->now_ms;
    if (!request && (message->kind != HANDSHAKE_RESPONSE || now_ms < message->issued_ms ||
                     now_ms - message->issued_ms >= HANDSHAKE_TIMEOUT_MS))
        return HANDSHAKE_IGNORED;
    uint64_t issued = request ? now_ms : message->issued_ms;
    uint64_t cookie = server->cookie(server->context, arrival->peer, message->nonce, issued);
    if (!cookie || (!request && cookie != message->cookie))
        return HANDSHAKE_ERR_COOKIE;
    handshake_t pending = {
        .identity = server->game, .nonce = message->nonce, .cookie = cookie, .issued_ms = issued
    };
    if (request)
        return handshake_emit(&pending, out, HANDSHAKE_CHALLENGE);
    pending.phase = HANDSHAKE_OPEN;
    pending.identity.salt = handshake_salt(cookie);
    pending.peer = arrival->peer;
    pending.server = true;
    pending.heard_ms = now_ms;
    handshake_sent(&pending, now_ms);
    *session = pending;
    return handshake_emit(session, out, HANDSHAKE_CONNECTED);
}

static bool handshake_check_timeout(handshake_t *session, uint64_t now_ms)
{
    assert(session != NULL);
    if (session->phase != HANDSHAKE_OPEN && session->phase != HANDSHAKE_REQUESTING &&
        session->phase != HANDSHAKE_RESPONDING)
        return false;
    if (now_ms < session->heard_ms || (session->sent && now_ms < session->sent_ms))
        return false;
    if (now_ms - session->heard_ms >= HANDSHAKE_TIMEOUT_MS) {
        session->phase = HANDSHAKE_TIMED_OUT;
        return false;
    }
    return true;
}

static handshake_status_t handshake_client(handshake_t *session, uint8_t *out,
                                            const handshake_arrival_t *arrival)
{
    assert(session != NULL && out != NULL && arrival != NULL);
    const handshake_message_t *message = &arrival->message;
    if (session->phase == HANDSHAKE_REQUESTING && message->kind == HANDSHAKE_CHALLENGE) {
        session->phase = HANDSHAKE_RESPONDING;
        session->cookie = message->cookie;
        session->issued_ms = message->issued_ms;
        handshake_sent(session, arrival->now_ms);
        return handshake_emit(session, out, HANDSHAKE_RESPONSE);
    }
    if (session->phase != HANDSHAKE_RESPONDING || message->kind != HANDSHAKE_CONNECTED ||
        message->cookie != session->cookie || message->issued_ms != session->issued_ms)
        return HANDSHAKE_IGNORED;
    session->identity = message->identity;
    session->phase = HANDSHAKE_OPEN;
    session->heard_ms = arrival->now_ms;
    return HANDSHAKE_OK;
}

static handshake_status_t handshake_refresh(handshake_t *session, uint8_t *out,
                                             const handshake_arrival_t *arrival)
{
    assert(session != NULL && session->phase == HANDSHAKE_OPEN);
    assert(out != NULL && arrival != NULL);
    const handshake_message_t *message = &arrival->message;
    bool same = message->cookie == session->cookie && message->issued_ms == session->issued_ms;
    if (session->server && message->kind == HANDSHAKE_RESPONSE && same &&
        arrival->now_ms - session->issued_ms < HANDSHAKE_TIMEOUT_MS)
        return handshake_emit(session, out, HANDSHAKE_CONNECTED);
    if (message->kind != HANDSHAKE_KEEPALIVE && message->kind != HANDSHAKE_DISCONNECT)
        return HANDSHAKE_IGNORED;
    if (session->identity.salt != message->identity.salt)
        return HANDSHAKE_IGNORED;
    session->heard_ms = arrival->now_ms;
    if (message->kind == HANDSHAKE_DISCONNECT)
        session->phase = HANDSHAKE_CLOSED;
    return HANDSHAKE_OK;
}
