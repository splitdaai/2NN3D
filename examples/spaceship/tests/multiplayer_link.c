/* multiplayer_link.c: handshake, reliable flight guide and measured input traffic. */

#include <assert.h>

#include "multiplayer_link.h"

enum {
    FLIGHT_GUIDE = SERVER_DATA + 1,
    FLIGHT_DELAY_MS = 40,
    FLIGHT_RETRY_MS = 180,
    FLIGHT_LOSS = NET_RATE_SCALE / 10,
    FLIGHT_BYTES_PER_S = 16384
};
static const float FLIGHT_ALIGNMENT = 0.999f;
static const float FLIGHT_PI = 3.14159265f;

/* Encode one circuit in a dedicated reliable window. */
static flight_status_t flight_link_queue(flight_link_t *link);
/* Send the next due guide fragment, if any. */
static flight_status_t flight_link_retry(flight_link_t *link);
/* Encode one reliable frame or its ack-only response for a borrowed endpoint. */
static flight_status_t flight_link_guide(flight_link_t *link, size_t from,
                                        packet_message_t *message);
/* Verify a guide packet or receipt against the negotiated identity. */
static flight_status_t flight_link_route(flight_link_t *link, size_t from,
                                        const net_event_t *event);
/* Reassemble in order, acknowledging duplicates even after completion. */
static flight_status_t flight_link_accept(flight_link_t *link, const packet_message_t *message);
/* Publish the received guide only after decoding every entry. */
static flight_status_t flight_link_decode(flight_link_t *link);
/* Advance the client side of a borrowed control exchange. */
static flight_status_t flight_link_control(flight_link_t *link, const net_event_t *event);
/* Send one routed client datagram under the shared byte allowance. */
static flight_status_t flight_link_write(flight_link_t *link, const uint8_t *wire, size_t size);

flight_status_t flight_link_init(flight_link_t *link, uint32_t seed)
{
    if (!link)
        return FLIGHT_ERR_ARG;
    net_loop_config_t cfg = {.seed = seed, .loss = FLIGHT_LOSS, .delay_ms = FLIGHT_DELAY_MS};
    net_status_t opened = net_loop_create(link->ends, &cfg);
    if (opened != NET_OK)
        return FLIGHT_ERR_BOOT;
    net_event_t event = {0};
    net_status_t connected = net_poll(link->ends[FLIGHT_CLIENT], &event);
    if (connected != NET_OK || event.kind != NET_CONNECTED)
        return FLIGHT_ERR_BOOT;
    handshake_connect_t connect = {.peer = event.peer, .nonce = seed, .game = link->identity};
    handshake_status_t started = handshake_init(&link->session, connect, 0);
    if (started != HANDSHAKE_OK)
        return FLIGHT_ERR_BOOT;
    packet_status_t budget = packet_budget_init(&link->budget, PACKET_ROUTED_BYTES,
                                                FLIGHT_BYTES_PER_S);
    if (budget != PACKET_OK)
        return FLIGHT_ERR_BOOT;
    fragment_status_t status = fragment_init(&link->fragments, link->storage,
                                              sizeof(link->storage), HANDSHAKE_TIMEOUT_MS);
    if (status != FRAGMENT_OK)
        return FLIGHT_ERR_BOOT;
    return flight_link_queue(link);
}

void flight_link_deinit(flight_link_t *link)
{
    if (!link)
        return;
    for (size_t i = 0; i < FLIGHT_ENDS; i++) {
        net_destroy(link->ends[i]);
        link->ends[i] = NULL;
    }
}

flight_status_t flight_link_advance(flight_link_t *link, uint64_t now_ms)
{
    if (!link || now_ms < link->now_ms || now_ms - link->now_ms > UINT32_MAX)
        return FLIGHT_ERR_ARG;
    uint32_t delta = (uint32_t)(now_ms - link->now_ms);
    link->now_ms = now_ms;
    net_status_t moved = net_loop_advance(link->ends[FLIGHT_CLIENT], delta);
    if (moved != NET_OK)
        return FLIGHT_ERR_STEP;
    bool expired = fragment_expire(&link->fragments, now_ms);
    if (expired)
        return FLIGHT_ERR_STEP;
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    bool send = handshake_poll(&link->session, wire + PACKET_ROUTE_BYTES, now_ms);
    if (link->session.phase == HANDSHAKE_TIMED_OUT)
        return FLIGHT_ERR_STEP;
    if (send) {
        flight_status_t status = flight_link_write(link, wire, sizeof(wire));
        if (status != FLIGHT_OK)
            return status;
    }
    return flight_link_retry(link);
}

flight_status_t flight_link_host(flight_link_t *link, server_t *server, void *context,
                                const net_event_t *event)
{
    if (!link || !server || !context || !event)
        return FLIGHT_ERR_ARG;
    if (event->kind == NET_CONNECTED)
        link->host_peer = event->peer;
    if (event->kind == NET_DATAGRAM && event->size && event->bytes[0] == FLIGHT_GUIDE)
        return flight_link_route(link, FLIGHT_CLIENT, event);
    server_source_t source = {.endpoint = link->ends[FLIGHT_HOST], .data = context};
    server_status_t result = server_receive(server, source, event);
    return result == SERVER_OK || result == SERVER_IGNORED ? FLIGHT_OK : FLIGHT_ERR_STEP;
}

flight_status_t flight_link_read(flight_link_t *link, packet_message_t *out,
                                const net_event_t *event)
{
    if (!link || !out || !event || !event->size || event->kind != NET_DATAGRAM)
        return FLIGHT_ERR_ARG;
    out->size = 0;
    if (event->bytes[0] == PACKET_CONTROL)
        return flight_link_control(link, event);
    if (event->bytes[0] == FLIGHT_GUIDE)
        return flight_link_route(link, FLIGHT_HOST, event);
    if (event->bytes[0] != SERVER_DATA)
        return FLIGHT_ERR_STEP;
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_ack_t ack = {0};
    packet_identity_t identity = link->session.identity;
    packet_status_t status = packet_frame(&reader, out, &ack, identity);
    if (status != PACKET_OK)
        return FLIGHT_ERR_STEP;
    bool live = handshake_activity(&link->session, event->peer, identity, link->now_ms);
    if (!live)
        return FLIGHT_ERR_STEP;
    bool fresh = packet_record(&link->snapshots, out->sequence);
    if (!fresh)
        out->size = 0;
    bool updated = packet_loss_update(&link->loss, &ack, link->next);
    if (updated && (uint16_t)(link->next - ack.latest) <= PACKET_WINDOW)
        link->rtt_ms = link->now_ms - link->sent[ack.latest % PACKET_WINDOW];
    return FLIGHT_OK;
}

flight_status_t flight_link_send(flight_link_t *link, packet_message_t *message)
{
    if (!link || !message)
        return FLIGHT_ERR_ARG;
    uint8_t wire[PACKET_ROUTED_BYTES] = {SERVER_DATA};
    packet_stream_t stream = packet_writer(wire + PACKET_ROUTE_BYTES, PACKET_BYTES);
    message->sequence = link->next;
    packet_status_t result = packet_frame(&stream, message, &link->snapshots,
                                         link->session.identity);
    if (result != PACKET_OK)
        return FLIGHT_ERR_STEP;
    link->sent[link->next % PACKET_WINDOW] = link->now_ms;
    link->next++;
    return flight_link_write(link, wire, PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS);
}

static flight_status_t flight_link_queue(flight_link_t *link)
{
    assert(link);
    uint8_t guide[FLIGHT_GUIDE_BYTES] = {0};
    packet_stream_t stream = packet_writer(guide, sizeof(guide));
    const float turn_rad = FLIGHT_PI + FLIGHT_PI;
    for (size_t i = 0; i < FLIGHT_POINTS; i++) {
        float yaw = turn_rad * (float)i / (float)FLIGHT_POINTS;
        quat_t rotation = quat_from_euler(vec_make(0, yaw, 0));
        vec3_t direction = mat_forward(quat_matrix(rotation));
        packet_status_t status = packet_unit_vector(&stream, &direction);
        if (status != PACKET_OK)
            return FLIGHT_ERR_BOOT;
        status = packet_quaternion(&stream, &rotation);
        if (status != PACKET_OK)
            return FLIGHT_ERR_BOOT;
    }
    fragment_tx_t tx = {0};
    fragment_status_t result = fragment_tx_init(&tx, 1, guide, sizeof(guide));
    for (size_t i = 0; i < PACKET_WINDOW && result == FRAGMENT_OK; i++)
        result = fragment_enqueue(&tx, &link->guide);
    return result == FRAGMENT_COMPLETE ? FLIGHT_OK : FLIGHT_ERR_BOOT;
}

static flight_status_t flight_link_retry(flight_link_t *link)
{
    assert(link);
    if (!link->identity.salt)
        return FLIGHT_OK;
    packet_message_t message = {0};
    bool due = packet_due(&link->guide, &message, link->now_ms, FLIGHT_RETRY_MS);
    if (!due)
        return FLIGHT_OK;
    return flight_link_guide(link, FLIGHT_HOST, &message);
}

static flight_status_t flight_link_guide(flight_link_t *link, size_t from,
                                        packet_message_t *message)
{
    assert(link && message && from < FLIGHT_ENDS);
    uint8_t wire[PACKET_ROUTED_BYTES] = {FLIGHT_GUIDE};
    packet_stream_t stream = packet_writer(wire + PACKET_ROUTE_BYTES, PACKET_BYTES);
    packet_ack_t ack = from == FLIGHT_CLIENT ? link->received.ack : (packet_ack_t){0};
    packet_identity_t id = from == FLIGHT_CLIENT ? link->session.identity : link->identity;
    packet_status_t status = packet_frame(&stream, message, &ack, id);
    if (status != PACKET_OK)
        return FLIGHT_ERR_STEP;
    size_t size = PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS;
    if (from == FLIGHT_CLIENT)
        return flight_link_write(link, wire, size);
    net_status_t sent = net_send(link->ends[from], link->host_peer, wire, size);
    return sent == NET_OK ? FLIGHT_OK : FLIGHT_ERR_STEP;
}

static flight_status_t flight_link_route(flight_link_t *link, size_t from,
                                        const net_event_t *event)
{
    assert(link && event && event->size && from < FLIGHT_ENDS);
    if (link->session.phase != HANDSHAKE_OPEN)
        return FLIGHT_OK; /* A lost confirmation can delay the client. */
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    packet_identity_t id = from == FLIGHT_HOST ? link->session.identity : link->identity;
    packet_status_t status = packet_frame(&reader, &message, &ack, id);
    if (status != PACKET_OK)
        return FLIGHT_ERR_STEP;
    if (from == FLIGHT_HOST)
        return flight_link_accept(link, &message);
    (void)packet_confirm(&link->guide, &ack, link->now_ms);
    return FLIGHT_OK;
}

static flight_status_t flight_link_accept(flight_link_t *link, const packet_message_t *message)
{
    assert(link && message);
    (void)packet_accept(&link->received, message);
    packet_message_t piece = {0};
    for (size_t i = 0; i < PACKET_WINDOW; i++) {
        bool ready = packet_pop(&link->received, &piece);
        if (!ready)
            break;
        fragment_status_t status = fragment_receive(&link->fragments, piece.data,
                                                     piece.size, link->now_ms);
        if (status == FRAGMENT_COMPLETE)
            break;
        if (status != FRAGMENT_OK)
            return FLIGHT_ERR_STEP;
    }
    if (!link->ready && link->fragments.size == FLIGHT_GUIDE_BYTES && !link->fragments.active) {
        flight_status_t decoded = flight_link_decode(link);
        if (decoded != FLIGHT_OK)
            return decoded;
    }
    return flight_link_guide(link, FLIGHT_CLIENT, &(packet_message_t){0});
}

static flight_status_t flight_link_decode(flight_link_t *link)
{
    assert(link && link->fragments.size == FLIGHT_GUIDE_BYTES);
    packet_stream_t stream = packet_reader(link->storage, sizeof(link->storage));
    for (size_t i = 0; i < FLIGHT_POINTS; i++) {
        packet_status_t status = packet_unit_vector(&stream, &link->directions[i]);
        if (status != PACKET_OK)
            return FLIGHT_ERR_STEP;
        quat_t rotation = {0};
        status = packet_quaternion(&stream, &rotation);
        if (status != PACKET_OK)
            return FLIGHT_ERR_STEP;
        vec3_t facing = mat_forward(quat_matrix(rotation));
        if (vec_dot(facing, link->directions[i]) < FLIGHT_ALIGNMENT)
            return FLIGHT_ERR_STEP;
    }
    link->ready = true;
    return FLIGHT_OK;
}

static flight_status_t flight_link_control(flight_link_t *link, const net_event_t *event)
{
    assert(link && event && event->size);
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    handshake_datagram_t packet = {.peer = event->peer, .now_ms = link->now_ms,
        .data = event->bytes + PACKET_ROUTE_BYTES, .size = event->size - PACKET_ROUTE_BYTES};
    handshake_status_t status = handshake_receive(&link->session, wire + PACKET_ROUTE_BYTES,
                                                  NULL, packet);
    if (status == HANDSHAKE_REPLY)
        return flight_link_write(link, wire, sizeof(wire));
    return status == HANDSHAKE_OK || status == HANDSHAKE_IGNORED ? FLIGHT_OK : FLIGHT_ERR_STEP;
}

static flight_status_t flight_link_write(flight_link_t *link, const uint8_t *wire, size_t size)
{
    assert(link && wire && size);
    packet_status_t status = packet_budget_charge(&link->budget, link->now_ms, size);
    if (status != PACKET_OK)
        return FLIGHT_ERR_STEP;
    net_status_t sent = net_send(link->ends[FLIGHT_CLIENT], link->session.peer, wire, size);
    return sent == NET_OK ? FLIGHT_OK : FLIGHT_ERR_STEP;
}
