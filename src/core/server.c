/* server.c: fixed ticks, checked sessions and room-scoped datagrams. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "generation.h"
#include "nn3d/server.h"

static const double SERVER_MS_PER_S = 1000.0;

/* Renew delivery budgets before the optional poll. Propagate poll failures. */
static server_status_t server_step(server_t *server);
/* Expire unadmitted transport handles independently of game slots. */
static void server_expire_pending(server_t *server);
/* Maintain one live session on the unclamped clock. */
static void server_maintain(server_t *server, server_slot_t *slot);
/* Send one due piece, retry or acknowledgement for a live session. */
static void server_flush(server_slot_t *slot, uint64_t now_ms);
/* Read a reliable frame for an attached client within the shared receive budgets. */
static server_status_t server_reliable(server_t *server, server_slot_t *slot,
                                       const net_event_t *event);
/* Find a live slot on a borrowed endpoint, or NULL. */
static server_slot_t *server_find(server_t *server, net_t *endpoint, net_peer_t peer);
/* Resolve an unadmitted peer or register a new transport. */
static server_status_t server_pending(server_t *server, server_source_t source,
                                       const net_event_t *event);
/* Answer a challenge exchange without reserving any game state until OPEN. */
static server_status_t server_admit(server_t *server, server_pending_t *pending,
                                     const net_event_t *event);
/* Handle a control datagram from an admitted peer. */
static server_status_t server_control(server_t *server, server_slot_t *slot,
                                       const net_event_t *event);
/* Strip the control prefix from a borrowed datagram. */
static handshake_datagram_t server_datagram(const server_t *server, const net_event_t *event);
/* Send a routed control frame. Lost replies can be retried by the peer. */
static server_status_t server_reply(const server_client_t *client, const uint8_t *wire);
/* Publish a checked reference after admission. Fails on generation exhaustion. */
static server_status_t server_join(server_t *server, const server_pending_t *pending,
                                    handshake_t session, const uint8_t *wire);
/* Deliver one verified application frame within the current tick's limits. */
static server_status_t server_deliver(server_t *server, server_slot_t *slot,
                                       const net_event_t *event);
/* Emit a synchronous event to the borrowed game context. */
static void server_emit(const server_t *server, const server_event_t *event);
/* Invalidate the slot before publishing the old snapshot. */
static void server_remove(server_t *server, server_slot_t *slot, bool timed_out);
/* True if the borrowed bytes fit a nonempty frame. */
static bool server_is_payload(server_payload_t payload);

server_status_t server_init(server_t *server, server_cfg_t cfg)
{
    if (!server || !cfg.hooks || !cfg.hooks->event || !cfg.capacity ||
        cfg.capacity > NET_MAX_PEERS || !cfg.messages_per_client || !cfg.messages_per_tick ||
        !cfg.admission.cookie || cfg.admission.game.salt)
        return SERVER_ERR_ARG;
    timestep_t clock = {0};
    timestep_status_t status = timestep_init(&clock, cfg.timestep);
    if (status != TIMESTEP_OK)
        return SERVER_ERR_ARG;
    *server = (server_t){.cfg = cfg, .clock = clock};
    return SERVER_OK;
}

server_status_t server_advance(server_t *server, float elapsed_s)
{
    if (!server || !isfinite(elapsed_s) || elapsed_s < 0)
        return SERVER_ERR_ARG;
    double now = server->elapsed_ms + (double)elapsed_s * SERVER_MS_PER_S;
    if (now >= (double)UINT64_MAX)
        return SERVER_ERR_CLOCK;
    server->elapsed_ms = now;
    timestep_cfg_t cfg = server->clock.cfg;
    float due = server->clock.accumulator_s + elapsed_s;
    if (elapsed_s > cfg.max_frame_s || due >= ((float)cfg.max_steps + 1) * cfg.step_s)
        server->overruns++;
    if (elapsed_s > server->worst_frame_s)
        server->worst_frame_s = elapsed_s;
    size_t steps = 0;
    timestep_status_t advanced = timestep_advance(&server->clock, &steps, elapsed_s);
    if (advanced != TIMESTEP_OK)
        return SERVER_ERR_ARG;
    for (size_t step = 0; step < steps; step++) {
        server_status_t status = server_step(server);
        if (status != SERVER_OK)
            return status;
    }
    return SERVER_OK;
}

server_status_t server_receive(server_t *server, server_source_t source, const net_event_t *event)
{
    if (!server || !source.endpoint || !event || !event->peer.id ||
        (size_t)event->kind > NET_DISCONNECTED || event->size > NET_DATAGRAM_BYTES)
        return SERVER_ERR_ARG;
    server_slot_t *slot = server_find(server, source.endpoint, event->peer);
    bool reliable = event->kind == NET_DATAGRAM && event->size &&
                    event->bytes[0] == CLIENT_RELIABLE;
    if (reliable && (!slot || !slot->delivery))
        return SERVER_IGNORED;
    if (!slot)
        return server_pending(server, source, event);
    if (event->kind == NET_CONNECTED)
        return SERVER_ERR_PEER;
    if (event->kind == NET_DISCONNECTED) {
        server_remove(server, slot, false);
        return SERVER_OK;
    }
    if (!event->size)
        return SERVER_IGNORED;
    if (event->bytes[0] == PACKET_CONTROL)
        return server_control(server, slot, event);
    if (!reliable && event->bytes[0] != SERVER_DATA)
        return SERVER_IGNORED;
    if (slot->messages >= server->cfg.messages_per_client ||
        server->messages >= server->cfg.messages_per_tick)
        return SERVER_LIMIT;
    return reliable ? server_reliable(server, slot, event) : server_deliver(server, slot, event);
}

server_status_t server_attach_delivery(server_t *server, nn_ref_t ref, delivery_t *delivery,
                                        delivery_cfg_t cfg)
{
    server_client_t client = {0};
    server_status_t status = server_resolve(server, &client, ref);
    if (status != SERVER_OK)
        return status;
    server_slot_t *slot = &server->slots[ref.slot];
    if (!delivery || slot->delivery || cfg.route != CLIENT_RELIABLE)
        return SERVER_ERR_ARG;
    for (size_t i = 0; i < server->cfg.capacity; i++) {
        if (server->slots[i].delivery == delivery)
            return SERVER_ERR_ARG;
    }
    if (delivery_init(delivery, cfg) != DELIVERY_OK)
        return SERVER_ERR_ARG;
    slot->delivery = delivery;
    return SERVER_OK;
}

server_status_t server_resolve(const server_t *server, server_client_t *out, nn_ref_t ref)
{
    if (!server || !out)
        return SERVER_ERR_ARG;
    if (ref.slot >= server->cfg.capacity || !ref.generation ||
        server->slots[ref.slot].client.ref.generation != ref.generation)
        return SERVER_ERR_PEER;
    *out = server->slots[ref.slot].client;
    return SERVER_OK;
}

server_status_t server_leave(server_t *server, nn_ref_t ref)
{
    server_client_t client = {0};
    server_status_t status = server_resolve(server, &client, ref);
    if (status != SERVER_OK)
        return status;
    server_remove(server, &server->slots[ref.slot], false);
    return SERVER_OK;
}

server_status_t server_send(server_t *server, nn_ref_t ref, server_payload_t payload)
{
    if (!server_is_payload(payload))
        return SERVER_ERR_ARG;
    server_client_t client = {0};
    server_status_t status = server_resolve(server, &client, ref);
    if (status != SERVER_OK)
        return status;
    server_slot_t *slot = &server->slots[ref.slot];
    packet_message_t message = {.sequence = slot->next, .size = (uint16_t)payload.size};
    memcpy(message.data, payload.bytes, payload.size);
    uint8_t wire[PACKET_ROUTED_BYTES] = {SERVER_DATA};
    packet_stream_t stream = packet_writer(wire + PACKET_ROUTE_BYTES, PACKET_BYTES);
    packet_status_t encoded = packet_frame(&stream, &message, &slot->receipts, client.identity);
    if (encoded != PACKET_OK)
        return SERVER_ERR_SEND;
    size_t size = PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS;
    net_status_t sent = net_send(client.source.endpoint, client.peer, wire, size);
    if (sent != NET_OK)
        return SERVER_ERR_SEND;
    slot->next++;
    return SERVER_OK;
}

server_status_t server_kick(server_t *server, nn_ref_t ref, server_payload_t reason)
{
    server_status_t status = server_send(server, ref, reason);
    if (status != SERVER_OK && status != SERVER_ERR_SEND)
        return status;
    server_slot_t *slot = &server->slots[ref.slot];
    server_client_t client = slot->client;
    server_remove(server, slot, false);
    net_status_t closed = net_disconnect(client.source.endpoint, client.peer);
    return closed == NET_OK ? status : SERVER_ERR_SEND;
}

server_status_t server_broadcast(server_t *server, size_t *out_sent, size_t room,
                                 server_payload_t payload)
{
    if (!server || !out_sent || !server_is_payload(payload))
        return SERVER_ERR_ARG;
    *out_sent = 0;
    server_status_t result = SERVER_OK;
    for (size_t i = 0; i < server->cfg.capacity; i++) {
        server_client_t client = server->slots[i].client;
        if (!client.ref.generation || client.source.room != room)
            continue;
        server_status_t status = server_send(server, client.ref, payload);
        if (status == SERVER_OK)
            (*out_sent)++;
        else
            result = SERVER_ERR_SEND;
    }
    return result;
}

static server_status_t server_step(server_t *server)
{
    assert(server && server->cfg.hooks);
    server->tick++;
    server->messages = 0;
    for (size_t i = 0; i < server->cfg.capacity; i++)
        server->slots[i].messages = 0;
    server_expire_pending(server);
    const server_hooks_t *hooks = server->cfg.hooks;
    if (hooks->poll_tick) {
        server_status_t status = hooks->poll_tick(server->cfg.context);
        if (status != SERVER_OK)
            return status;
    }
    for (size_t i = 0; i < server->cfg.capacity; i++) {
        server_slot_t *slot = &server->slots[i];
        if (slot->client.ref.generation)
            server_maintain(server, slot);
    }
    server_emit(server, &(server_event_t){.kind = SERVER_TICK, .tick = server->tick});
    return SERVER_OK;
}

static void server_expire_pending(server_t *server)
{
    assert(server);
    uint64_t now = (uint64_t)server->elapsed_ms;
    for (size_t i = 0; i < SERVER_PENDING; i++) {
        server_pending_t *pending = &server->pending[i];
        if (!pending->peer.id || now - pending->started_ms < HANDSHAKE_TIMEOUT_MS)
            continue;
        (void)net_disconnect(pending->source.endpoint, pending->peer);
        *pending = (server_pending_t){0};
    }
}

static void server_maintain(server_t *server, server_slot_t *slot)
{
    assert(server && slot && slot->client.ref.generation);
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    bool send = handshake_poll(&slot->session, wire + PACKET_ROUTE_BYTES,
                               (uint64_t)server->elapsed_ms);
    uint64_t limit = server->cfg.idle_ticks;
    if (slot->session.phase != HANDSHAKE_OPEN ||
        (limit && server->tick - slot->last_message >= limit)) {
        server_remove(server, slot, true);
        return;
    }
    if (send)
        (void)server_reply(&slot->client, wire); /* Best effort until the next keepalive. */
    if (slot->delivery)
        server_flush(slot, (uint64_t)server->elapsed_ms);
}

static void server_flush(server_slot_t *slot, uint64_t now_ms)
{
    assert(slot && slot->delivery);
    const server_client_t *client = &slot->client;
    delivery_session_t session = {.identity = client->identity, .now_ms = now_ms};
    delivery_frame_t frame = {0};
    delivery_status_t status = delivery_write(slot->delivery, &frame, session);
    if (status != DELIVERY_OK)
        return; /* Nothing due, or this route has latched its fault for delivery_take. */
    /* A full queue loses one frame. The normal retry or a duplicate will answer it. */
    net_status_t sent = net_send(client->source.endpoint, client->peer, frame.bytes, frame.size);
    if (sent != NET_OK && sent != NET_DROPPED)
        slot->delivery->fault = DELIVERY_ERR_SEND;
}

static server_status_t server_reliable(server_t *server, server_slot_t *slot,
                                       const net_event_t *event)
{
    assert(server && slot && slot->delivery && event);
    delivery_session_t session = {
        .identity = slot->client.identity, .now_ms = (uint64_t)server->elapsed_ms
    };
    delivery_status_t status = delivery_read(slot->delivery, event, session);
    if (status == DELIVERY_IGNORED)
        return SERVER_IGNORED;
    if (status != DELIVERY_OK)
        return SERVER_ERR_DELIVERY;
    if (!handshake_activity(&slot->session, event->peer, session.identity, session.now_ms))
        return SERVER_IGNORED;
    slot->messages++;
    server->messages++;
    return SERVER_OK;
}

static server_slot_t *server_find(server_t *server, net_t *endpoint, net_peer_t peer)
{
    assert(server && endpoint && peer.id);
    for (size_t i = 0; i < server->cfg.capacity; i++) {
        server_slot_t *slot = &server->slots[i];
        if (slot->client.source.endpoint == endpoint && slot->client.peer.id == peer.id)
            return slot;
    }
    return NULL;
}

static server_status_t server_pending(server_t *server, server_source_t source,
                                       const net_event_t *event)
{
    assert(server && event && source.endpoint);
    server_pending_t *vacant = NULL;
    for (size_t i = 0; i < SERVER_PENDING; i++) {
        server_pending_t *item = &server->pending[i];
        if (!item->peer.id)
            vacant = item;
        if (item->source.endpoint == source.endpoint && item->peer.id == event->peer.id)
            return server_admit(server, item, event);
    }
    if (event->kind != NET_CONNECTED)
        return SERVER_ERR_PEER;
    if (!vacant)
        return SERVER_LIMIT;
    *vacant = (server_pending_t){.source = source, .peer = event->peer,
                                  .started_ms = (uint64_t)server->elapsed_ms};
    return SERVER_OK;
}

static server_status_t server_admit(server_t *server, server_pending_t *pending,
                                     const net_event_t *event)
{
    assert(server && pending && event);
    if (event->kind == NET_CONNECTED)
        return SERVER_ERR_PEER;
    if (event->kind == NET_DISCONNECTED) {
        *pending = (server_pending_t){0};
        return SERVER_OK;
    }
    if (event->size != SERVER_CONTROL_BYTES || event->bytes[0] != PACKET_CONTROL)
        return SERVER_IGNORED;
    handshake_t scratch = {0};
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    handshake_status_t result = handshake_receive(&scratch, wire + PACKET_ROUTE_BYTES,
        &server->cfg.admission, server_datagram(server, event));
    if (result != HANDSHAKE_REPLY)
        return SERVER_IGNORED;
    if (scratch.phase != HANDSHAKE_OPEN) {
        server_client_t peer = {.source = pending->source, .peer = pending->peer};
        return server_reply(&peer, wire);
    }
    server_status_t status = server_join(server, pending, scratch, wire);
    if (status != SERVER_ERR_SEND)
        *pending = (server_pending_t){0};
    return status;
}

static server_status_t server_control(server_t *server, server_slot_t *slot,
                                       const net_event_t *event)
{
    assert(server && slot && event);
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    handshake_status_t result = handshake_receive(&slot->session, wire + PACKET_ROUTE_BYTES,
        &server->cfg.admission, server_datagram(server, event));
    if (result == HANDSHAKE_REPLY)
        return server_reply(&slot->client, wire);
    if (result != HANDSHAKE_OK)
        return SERVER_IGNORED;
    if (slot->session.phase == HANDSHAKE_CLOSED) {
        (void)net_disconnect(slot->client.source.endpoint, slot->client.peer);
        server_remove(server, slot, false);
    }
    return SERVER_OK;
}

static handshake_datagram_t server_datagram(const server_t *server, const net_event_t *event)
{
    assert(server && event && event->size >= PACKET_ROUTE_BYTES);
    return (handshake_datagram_t){.peer = event->peer, .now_ms = (uint64_t)server->elapsed_ms,
        .data = event->bytes + PACKET_ROUTE_BYTES, .size = event->size - PACKET_ROUTE_BYTES};
}

static server_status_t server_reply(const server_client_t *client, const uint8_t *wire)
{
    assert(client && wire && wire[0] == PACKET_CONTROL);
    net_status_t sent = net_send(client->source.endpoint, client->peer, wire, SERVER_CONTROL_BYTES);
    return sent == NET_OK ? SERVER_OK : SERVER_ERR_SEND;
}

static server_status_t server_join(server_t *server, const server_pending_t *pending,
                                    handshake_t session, const uint8_t *wire)
{
    assert(server && pending && wire);
    assert(session.phase == HANDSHAKE_OPEN);
    size_t index = 0;
    while (index < server->cfg.capacity && server->slots[index].client.ref.generation)
        index++;
    if (index == server->cfg.capacity)
        return SERVER_FULL;
    nn_ref_t ref = {.slot = index, .generation = nn_issue_generation()};
    if (!ref.generation)
        return SERVER_ERR_GENERATION;
    server_client_t client = {.ref = ref, .source = pending->source, .peer = session.peer,
                              .identity = session.identity};
    server_status_t status = server_reply(&client, wire);
    if (status != SERVER_OK)
        return status;
    server->slots[index] = (server_slot_t){.client = client, .session = session,
                                            .last_message = server->tick};
    server_event_t event = {.kind = SERVER_JOIN, .tick = server->tick, .client = client};
    server_emit(server, &event);
    return SERVER_OK;
}

static server_status_t server_deliver(server_t *server, server_slot_t *slot,
                                       const net_event_t *event)
{
    assert(server && slot && event && event->size >= PACKET_ROUTE_BYTES);
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    packet_identity_t identity = slot->client.identity;
    packet_status_t decoded = packet_frame(&reader, &message, &ack, identity);
    if (decoded != PACKET_OK || !message.size)
        return SERVER_IGNORED;
    bool fresh = packet_record(&slot->receipts, message.sequence);
    if (!fresh)
        return SERVER_IGNORED;
    bool live = handshake_activity(&slot->session, event->peer, identity,
                                   (uint64_t)server->elapsed_ms);
    if (!live)
        return SERVER_IGNORED;
    slot->messages++;
    server->messages++;
    slot->last_message = server->tick;
    server_event_t delivered = {.kind = SERVER_MESSAGE, .tick = server->tick,
        .client = slot->client, .bytes = message.data, .size = message.size};
    server_emit(server, &delivered);
    return SERVER_OK;
}

static void server_emit(const server_t *server, const server_event_t *event)
{
    assert(server && event);
    const server_hooks_t *hooks = server->cfg.hooks;
    hooks->event(server->cfg.context, event);
}

static void server_remove(server_t *server, server_slot_t *slot, bool timed_out)
{
    assert(server && slot && slot->client.ref.generation);
    server_event_t event = {.kind = SERVER_LEAVE, .tick = server->tick,
                            .client = slot->client, .timed_out = timed_out};
    *slot = (server_slot_t){0};
    server_emit(server, &event);
}

static bool server_is_payload(server_payload_t payload)
{
    return payload.bytes && payload.size && payload.size <= PACKET_PAYLOAD;
}
