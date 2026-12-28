/* client.c: one client session driven by transport events and a caller-supplied clock. */

#include <assert.h>
#include <string.h>

#include "nn3d/client.h"

/* True while this many bytes fit the rolling byte budget. */
static bool client_has_room(const client_t *client, size_t bytes);
/* Charge and send one complete routed datagram. */
static client_status_t client_write(client_t *client, const uint8_t *bytes, size_t size);
/* Send the next request, response, keepalive or disconnect notice when due. */
static client_status_t client_poll_session(client_t *client);
/* Send reliable pieces and acknowledgements until none is due or the budget is spent. */
static client_status_t client_flush(client_t *client);
/* Apply one handshake datagram and send its reply. */
static client_status_t client_control(client_t *client, const net_event_t *event);
/* Start the handshake with a newly connected transport. */
static client_status_t client_connect(client_t *client, net_peer_t peer);
/* Record the end of the transport. A closing session counts as an orderly close. */
static client_status_t client_drop(client_t *client, net_peer_t peer);
/* Decode one SERVER_DATA datagram. Leave out empty unless it is new. */
static client_status_t client_datagram(client_t *client, packet_message_t *out,
                                       const net_event_t *event);
/* Apply one CLIENT_RELIABLE datagram and refresh the session. */
static client_status_t client_reliable(client_t *client, const net_event_t *event);
/* Update the loss estimate and round trip from the server's receipts. */
static void client_measure(client_t *client, const packet_ack_t *ack);
/* Translate a delivery result. Route errors end the session. */
static client_status_t client_delivery(delivery_status_t status);

client_status_t client_init(client_t *client, const client_cfg_t *cfg)
{
    if (!client || !cfg || !cfg->net || !cfg->nonce || cfg->game.salt ||
        cfg->bytes_per_s < CLIENT_MIN_BYTES_PER_S)
        return CLIENT_ERR_ARG;
    delivery_cfg_t reliable = {
        .storage = cfg->storage, .capacity = cfg->capacity, .transfer_ms = cfg->transfer_ms,
        .retry_ms = cfg->retry_ms, .route = CLIENT_RELIABLE
    };
    /* The checks above leave the delivery settings as the only possible failure. */
    delivery_status_t checked = delivery_init(&client->delivery, reliable);
    if (checked != DELIVERY_OK)
        return CLIENT_ERR_ARG;
    client->net = cfg->net;
    client->game = cfg->game;
    client->nonce = cfg->nonce;
    client->now_ms = 0;
    client->session = (handshake_t){0};
    client->receipts = (packet_ack_t){0};
    client->loss = (packet_loss_t){0};
    client->rtt_ms = 0;
    client->sent_bytes = 0;
    client->received_bytes = 0;
    client->next = 0;
    client->sampled = 0;
    client->has_sample = false;
    client->lost = false;
    /* Every datagram already has a fixed size limit, so only the rolling second applies. */
    packet_status_t budget = packet_budget_init(&client->budget, cfg->bytes_per_s,
                                                cfg->bytes_per_s);
    return budget == PACKET_OK ? CLIENT_OK : CLIENT_ERR_ARG;
}

client_status_t client_advance(client_t *client, uint64_t now_ms)
{
    if (!client || !client->net)
        return CLIENT_ERR_ARG;
    if (now_ms < client->now_ms)
        return CLIENT_ERR_TIME;
    client->now_ms = now_ms;
    if (client_phase(client) > CLIENT_CLOSING)
        return CLIENT_ENDED;
    client_status_t status = client_poll_session(client);
    if (status == CLIENT_OK && client_phase(client) == CLIENT_OPEN)
        status = client_flush(client);
    if (status < CLIENT_OK)
        return status;
    return client_phase(client) > CLIENT_CLOSING ? CLIENT_ENDED : CLIENT_OK;
}

client_status_t client_receive(client_t *client, packet_message_t *out, const net_event_t *event)
{
    if (!client || !client->net || !out || !event)
        return CLIENT_ERR_ARG;
    out->size = 0;
    if (client_phase(client) > CLIENT_CLOSING)
        return CLIENT_ENDED;
    if (event->kind == NET_CONNECTED)
        return client_connect(client, event->peer);
    if (event->kind == NET_DISCONNECTED)
        return client_drop(client, event->peer);
    if (!event->size || event->peer.id != client->session.peer.id)
        return CLIENT_IGNORED;
    client->received_bytes += event->size;
    if (event->bytes[0] == PACKET_CONTROL)
        return client_control(client, event);
    /* The server can open first and send data before its confirmation arrives. */
    if (client_phase(client) != CLIENT_OPEN)
        return CLIENT_IGNORED;
    if (event->bytes[0] == CLIENT_RELIABLE)
        return client_reliable(client, event);
    return client_datagram(client, out, event);
}

client_status_t client_send(client_t *client, delivery_payload_t payload)
{
    if (!client || !payload.bytes || !payload.size || payload.size > PACKET_PAYLOAD)
        return CLIENT_ERR_ARG;
    if (client_phase(client) != CLIENT_OPEN)
        return CLIENT_ERR_STATE;
    size_t size = PACKET_ROUTE_BYTES + PACKET_HEADER_BYTES + payload.size;
    /* Steady game data would otherwise keep a full reliable piece from ever fitting. */
    bool waiting = client->delivery.reply || !delivery_is_idle(&client->delivery);
    if (!client_has_room(client, waiting ? size + PACKET_ROUTED_BYTES : size))
        return CLIENT_LIMIT;
    packet_message_t message = {.sequence = client->next, .size = (uint16_t)payload.size};
    memcpy(message.data, payload.bytes, payload.size);
    uint8_t wire[PACKET_ROUTED_BYTES] = {SERVER_DATA};
    packet_stream_t stream = packet_writer(wire + PACKET_ROUTE_BYTES, PACKET_BYTES);
    packet_status_t framed = packet_frame(&stream, &message, &client->receipts,
                                          client->session.identity);
    if (framed != PACKET_OK)
        return CLIENT_ERR_ARG;
    client->sent_ms[client->next % PACKET_WINDOW] = client->now_ms;
    client->next++;
    return client_write(client, wire, size);
}

client_status_t client_queue(client_t *client, delivery_payload_t message)
{
    if (!client || !client->net)
        return CLIENT_ERR_ARG;
    if (client_phase(client) > CLIENT_OPEN)
        return CLIENT_ERR_STATE;
    return client_delivery(delivery_send(&client->delivery, message));
}

client_status_t client_take(client_t *client, delivery_payload_t *out)
{
    if (!client || !client->net || !out)
        return CLIENT_ERR_ARG;
    return client_delivery(delivery_take(&client->delivery, out, client->now_ms));
}

void client_disconnect(client_t *client)
{
    if (!client)
        return;
    if (client->session.phase == HANDSHAKE_IDLE)
        client->session.phase = HANDSHAKE_CLOSED;
    handshake_disconnect(&client->session);
}

client_phase_t client_phase(const client_t *client)
{
    if (!client)
        return CLIENT_WAITING;
    /* An orderly close or timeout keeps its reason if the transport then drops. */
    switch (client->session.phase) {
    case HANDSHAKE_CLOSED:
        return CLIENT_CLOSED;
    case HANDSHAKE_TIMED_OUT:
        return CLIENT_TIMED_OUT;
    default:
        break;
    }
    if (client->lost)
        return CLIENT_LOST;
    if (client->delivery.fault != DELIVERY_OK)
        return CLIENT_FAILED;
    switch (client->session.phase) {
    case HANDSHAKE_IDLE:
        return CLIENT_WAITING;
    case HANDSHAKE_OPEN:
        return CLIENT_OPEN;
    case HANDSHAKE_CLOSING:
        return CLIENT_CLOSING;
    default:
        return CLIENT_CONNECTING;
    }
}

client_stats_t client_stats(const client_t *client)
{
    if (!client)
        return (client_stats_t){0};
    return (client_stats_t){
        .loss = packet_loss_fraction(&client->loss), .rtt_ms = client->rtt_ms,
        .sent_bytes = client->sent_bytes, .received_bytes = client->received_bytes
    };
}

static bool client_has_room(const client_t *client, size_t bytes)
{
    assert(client && bytes);
    packet_plan_t plan = {0};
    packet_offer_t offer = {.fixed_bits = bytes * PACKET_BYTE_BITS};
    return packet_budget_plan(&client->budget, &plan, client->now_ms, offer) == PACKET_OK;
}

static client_status_t client_write(client_t *client, const uint8_t *bytes, size_t size)
{
    assert(client && bytes && size);
    packet_status_t charged = packet_budget_charge(&client->budget, client->now_ms, size);
    if (charged != PACKET_OK)
        return CLIENT_LIMIT;
    net_status_t sent = net_send(client->net, client->session.peer, bytes, size);
    if (sent == NET_DROPPED)
        return CLIENT_LIMIT;
    if (sent != NET_OK)
        return CLIENT_ERR_SEND;
    client->sent_bytes += size;
    return CLIENT_OK;
}

static client_status_t client_poll_session(client_t *client)
{
    assert(client);
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    /* handshake_poll counts its output as sent, so ask only when it can go out. */
    if (!client_has_room(client, sizeof(wire)))
        return CLIENT_OK;
    bool due = handshake_poll(&client->session, wire + PACKET_ROUTE_BYTES, client->now_ms);
    if (!due)
        return CLIENT_OK;
    client_status_t status = client_write(client, wire, sizeof(wire));
    return status == CLIENT_LIMIT ? CLIENT_OK : status;
}

static client_status_t client_flush(client_t *client)
{
    assert(client);
    delivery_session_t session = {.identity = client->session.identity, .now_ms = client->now_ms};
    /* Leave room for a full piece first, because delivery_write counts it as sent. */
    while (client_has_room(client, PACKET_ROUTED_BYTES)) {
        delivery_frame_t frame = {0};
        delivery_status_t due = delivery_write(&client->delivery, &frame, session);
        if (due != DELIVERY_OK)
            return CLIENT_OK; /* Nothing is due, or client_phase now reports the fault. */
        client_status_t status = client_write(client, frame.bytes, frame.size);
        if (status != CLIENT_OK)
            return status == CLIENT_LIMIT ? CLIENT_OK : status;
    }
    return CLIENT_OK;
}

static client_status_t client_control(client_t *client, const net_event_t *event)
{
    assert(client && event && event->size);
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    handshake_datagram_t datagram = {
        .peer = event->peer, .now_ms = client->now_ms, .data = event->bytes + PACKET_ROUTE_BYTES,
        .size = event->size - PACKET_ROUTE_BYTES
    };
    handshake_status_t status = handshake_receive(&client->session, wire + PACKET_ROUTE_BYTES,
                                                  NULL, datagram);
    if (client_phase(client) > CLIENT_CLOSING)
        return CLIENT_ENDED;
    if (status == HANDSHAKE_REPLY) {
        /* A reply the budget holds back goes out with the next handshake retry. */
        client_status_t sent = client_write(client, wire, sizeof(wire));
        return sent == CLIENT_LIMIT ? CLIENT_OK : sent;
    }
    return status == HANDSHAKE_OK ? CLIENT_OK : CLIENT_IGNORED;
}

static client_status_t client_connect(client_t *client, net_peer_t peer)
{
    assert(client);
    if (client->session.phase != HANDSHAKE_IDLE)
        return CLIENT_IGNORED;
    handshake_connect_t connect = {.game = client->game, .peer = peer, .nonce = client->nonce};
    handshake_status_t started = handshake_init(&client->session, connect, client->now_ms);
    return started == HANDSHAKE_OK ? CLIENT_OK : CLIENT_ERR_ARG;
}

static client_status_t client_drop(client_t *client, net_peer_t peer)
{
    assert(client);
    /* A failed connection attempt has no session peer yet. */
    if (client->session.peer.id && client->session.peer.id != peer.id)
        return CLIENT_IGNORED;
    /* The server disconnects as soon as the first notice arrives. */
    if (client->session.phase == HANDSHAKE_CLOSING)
        client->session.phase = HANDSHAKE_CLOSED;
    client->lost = true;
    return CLIENT_ENDED;
}

static client_status_t client_datagram(client_t *client, packet_message_t *out,
                                       const net_event_t *event)
{
    assert(client && out && event && event->size);
    if (event->bytes[0] != SERVER_DATA)
        return CLIENT_IGNORED;
    packet_identity_t identity = client->session.identity;
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    packet_status_t decoded = packet_frame(&reader, &message, &ack, identity);
    if (decoded != PACKET_OK)
        return CLIENT_IGNORED;
    bool live = handshake_activity(&client->session, event->peer, identity, client->now_ms);
    if (!live)
        return CLIENT_ENDED;
    client_measure(client, &ack);
    if (!message.size)
        return CLIENT_OK;
    bool fresh = packet_record(&client->receipts, message.sequence);
    if (!fresh)
        return CLIENT_IGNORED;
    *out = message;
    return CLIENT_OK;
}

static client_status_t client_reliable(client_t *client, const net_event_t *event)
{
    assert(client && event);
    delivery_session_t session = {.identity = client->session.identity, .now_ms = client->now_ms};
    delivery_status_t status = delivery_read(&client->delivery, event, session);
    if (status != DELIVERY_OK)
        return client_delivery(status);
    bool live = handshake_activity(&client->session, event->peer, session.identity,
                                   client->now_ms);
    return live ? CLIENT_OK : CLIENT_ENDED;
}

static void client_measure(client_t *client, const packet_ack_t *ack)
{
    assert(client && ack);
    /* Late receipts can fill gaps in the loss map. Only a newer receipt samples RTT. */
    if (!packet_loss_update(&client->loss, ack, client->next))
        return;
    if ((uint16_t)(client->next - ack->latest) > PACKET_WINDOW ||
        (client->has_sample && !packet_is_newer(ack->latest, client->sampled)))
        return;
    client->sampled = ack->latest;
    client->has_sample = true;
    client->rtt_ms = client->now_ms - client->sent_ms[ack->latest % PACKET_WINDOW];
}

static client_status_t client_delivery(delivery_status_t status)
{
    switch (status) {
    case DELIVERY_OK:
        return CLIENT_OK;
    case DELIVERY_EMPTY:
        return CLIENT_EMPTY;
    case DELIVERY_BUSY:
        return CLIENT_BUSY;
    case DELIVERY_IGNORED:
        return CLIENT_IGNORED;
    case DELIVERY_ERR_ARG:
        return CLIENT_ERR_ARG;
    default:
        return CLIENT_ENDED;
    }
}
