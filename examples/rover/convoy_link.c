/* convoy_link.c: handshake, reliable driving guide and measured input traffic. */

#include <assert.h>

#include "convoy_link.h"

enum {
    CONVOY_GUIDE = SERVER_DATA + 1,
    CONVOY_DELAY_MS = 40,
    CONVOY_RETRY_MS = 180,
    CONVOY_LOSS = NET_RATE_SCALE / 10,
    CONVOY_BYTES_PER_S = 16384
};

const float CONVOY_PI = 3.14159265f;

/* Encode one circuit in a dedicated reliable window. */
static rover_status_t convoy_link_queue(convoy_link_t *link);
/* Send the next due guide fragment, if any. */
static rover_status_t convoy_link_retry(convoy_link_t *link);
/* Encode one reliable frame or its ack-only response for a borrowed endpoint. */
static rover_status_t convoy_link_guide(convoy_link_t *link, size_t from,
                                        packet_message_t *message);
/* Verify a guide packet or receipt against the negotiated identity. */
static rover_status_t convoy_link_route(convoy_link_t *link, size_t from,
                                        const net_event_t *event);
/* Reassemble in order, acknowledging duplicates even after completion. */
static rover_status_t convoy_link_accept(convoy_link_t *link, const packet_message_t *message);
/* Publish the received guide only after decoding every entry. */
static rover_status_t convoy_link_decode(convoy_link_t *link);
/* Advance the client side of a borrowed control exchange. */
static rover_status_t convoy_link_control(convoy_link_t *link, const net_event_t *event);
/* Send one routed client datagram under the shared byte allowance. */
static rover_status_t convoy_link_write(convoy_link_t *link, const uint8_t *wire, size_t size);

rover_status_t convoy_link_init(convoy_link_t *link, uint32_t seed)
{
    if (!link)
        return ROVER_ERR_ARG;
    net_loop_config_t cfg = {.seed = seed, .loss = CONVOY_LOSS, .delay_ms = CONVOY_DELAY_MS};
    net_status_t opened = net_loop_create(link->ends, &cfg);
    if (opened != NET_OK)
        return ROVER_ERR_BOOT;
    net_event_t event = {0};
    net_status_t connected = net_poll(link->ends[CONVOY_CLIENT], &event);
    if (connected != NET_OK || event.kind != NET_CONNECTED)
        return ROVER_ERR_BOOT;
    handshake_connect_t connect = {.peer = event.peer, .nonce = seed, .game = link->identity};
    handshake_status_t started = handshake_init(&link->session, connect, 0);
    if (started != HANDSHAKE_OK)
        return ROVER_ERR_BOOT;
    packet_status_t budget = packet_budget_init(&link->budget, PACKET_ROUTED_BYTES,
                                                CONVOY_BYTES_PER_S);
    if (budget != PACKET_OK)
        return ROVER_ERR_BOOT;
    fragment_status_t status = fragment_init(&link->fragments, link->storage,
                                              sizeof(link->storage), HANDSHAKE_TIMEOUT_MS);
    if (status != FRAGMENT_OK)
        return ROVER_ERR_BOOT;
    return convoy_link_queue(link);
}

void convoy_link_deinit(convoy_link_t *link)
{
    if (!link)
        return;
    for (size_t i = 0; i < CONVOY_ENDS; i++) {
        net_destroy(link->ends[i]);
        link->ends[i] = NULL;
    }
}

rover_status_t convoy_link_advance(convoy_link_t *link, uint64_t now_ms)
{
    if (!link || now_ms < link->now_ms || now_ms - link->now_ms > UINT32_MAX)
        return ROVER_ERR_ARG;
    uint32_t delta = (uint32_t)(now_ms - link->now_ms);
    link->now_ms = now_ms;
    net_status_t moved = net_loop_advance(link->ends[CONVOY_CLIENT], delta);
    if (moved != NET_OK)
        return ROVER_ERR_STEP;
    bool expired = fragment_expire(&link->fragments, now_ms);
    if (expired)
        return ROVER_ERR_STEP;
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    bool send = handshake_poll(&link->session, wire + PACKET_ROUTE_BYTES, now_ms);
    if (link->session.phase == HANDSHAKE_TIMED_OUT)
        return ROVER_ERR_STEP;
    if (send) {
        rover_status_t status = convoy_link_write(link, wire, sizeof(wire));
        if (status != ROVER_OK)
            return status;
    }
    return convoy_link_retry(link);
}

rover_status_t convoy_link_host(convoy_link_t *link, server_t *server, void *context,
                                const net_event_t *event)
{
    if (!link || !server || !context || !event)
        return ROVER_ERR_ARG;
    if (event->kind == NET_CONNECTED)
        link->host_peer = event->peer;
    if (event->kind == NET_DATAGRAM && event->size && event->bytes[0] == CONVOY_GUIDE)
        return convoy_link_route(link, CONVOY_CLIENT, event);
    server_source_t source = {.endpoint = link->ends[CONVOY_HOST], .data = context};
    server_status_t result = server_receive(server, source, event);
    return result == SERVER_OK || result == SERVER_IGNORED ? ROVER_OK : ROVER_ERR_STEP;
}

rover_status_t convoy_link_read(convoy_link_t *link, packet_message_t *out,
                                const net_event_t *event)
{
    if (!link || !out || !event || !event->size || event->kind != NET_DATAGRAM)
        return ROVER_ERR_ARG;
    out->size = 0;
    link->bytes += event->size;
    if (event->bytes[0] == PACKET_CONTROL)
        return convoy_link_control(link, event);
    if (event->bytes[0] == CONVOY_GUIDE)
        return convoy_link_route(link, CONVOY_HOST, event);
    if (event->bytes[0] != SERVER_DATA)
        return ROVER_ERR_STEP;
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_ack_t ack = {0};
    packet_identity_t identity = link->session.identity;
    packet_status_t status = packet_frame(&reader, out, &ack, identity);
    if (status != PACKET_OK)
        return ROVER_ERR_STEP;
    bool live = handshake_activity(&link->session, event->peer, identity, link->now_ms);
    if (!live)
        return ROVER_ERR_STEP;
    bool fresh = packet_record(&link->snapshots, out->sequence);
    if (!fresh)
        out->size = 0;
    bool updated = packet_loss_update(&link->loss, &ack, link->next);
    if (updated && (uint16_t)(link->next - ack.latest) <= PACKET_WINDOW)
        link->rtt_ms = link->now_ms - link->sent[ack.latest % PACKET_WINDOW];
    return ROVER_OK;
}

rover_status_t convoy_link_send(convoy_link_t *link, packet_message_t *message)
{
    if (!link || !message)
        return ROVER_ERR_ARG;
    uint8_t wire[PACKET_ROUTED_BYTES] = {SERVER_DATA};
    packet_stream_t stream = packet_writer(wire + PACKET_ROUTE_BYTES, PACKET_BYTES);
    message->sequence = link->next;
    packet_status_t result = packet_frame(&stream, message, &link->snapshots,
                                         link->session.identity);
    if (result != PACKET_OK)
        return ROVER_ERR_STEP;
    link->sent[link->next % PACKET_WINDOW] = link->now_ms;
    link->next++;
    return convoy_link_write(link, wire, PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS);
}

static rover_status_t convoy_link_queue(convoy_link_t *link)
{
    assert(link);
    uint8_t guide[CONVOY_GUIDE_BYTES] = {0};
    packet_stream_t stream = packet_writer(guide, sizeof(guide));
    const float turn_rad = CONVOY_PI + CONVOY_PI;
    for (size_t i = 0; i < CONVOY_POINTS; i++) {
        float yaw = turn_rad * (float)i / (float)CONVOY_POINTS;
        quat_t rotation = quat_from_euler(vec_make(0, yaw, 0));
        vec3_t direction = mat_forward(quat_matrix(rotation));
        packet_status_t status = packet_unit_vector(&stream, &direction);
        if (status != PACKET_OK)
            return ROVER_ERR_BOOT;
        status = packet_quaternion(&stream, &rotation);
        if (status != PACKET_OK)
            return ROVER_ERR_BOOT;
    }
    fragment_tx_t tx = {0};
    fragment_status_t result = fragment_tx_init(&tx, 1, guide, sizeof(guide));
    for (size_t i = 0; i < PACKET_WINDOW && result == FRAGMENT_OK; i++)
        result = fragment_enqueue(&tx, &link->guide);
    return result == FRAGMENT_COMPLETE ? ROVER_OK : ROVER_ERR_BOOT;
}

static rover_status_t convoy_link_retry(convoy_link_t *link)
{
    assert(link);
    if (!link->identity.salt)
        return ROVER_OK;
    packet_message_t message = {0};
    bool due = packet_due(&link->guide, &message, link->now_ms, CONVOY_RETRY_MS);
    if (!due)
        return ROVER_OK;
    return convoy_link_guide(link, CONVOY_HOST, &message);
}

static rover_status_t convoy_link_guide(convoy_link_t *link, size_t from,
                                        packet_message_t *message)
{
    assert(link && message && from < CONVOY_ENDS);
    uint8_t wire[PACKET_ROUTED_BYTES] = {CONVOY_GUIDE};
    packet_stream_t stream = packet_writer(wire + PACKET_ROUTE_BYTES, PACKET_BYTES);
    packet_ack_t ack = from == CONVOY_CLIENT ? link->received.ack : (packet_ack_t){0};
    packet_identity_t id = from == CONVOY_CLIENT ? link->session.identity : link->identity;
    packet_status_t status = packet_frame(&stream, message, &ack, id);
    if (status != PACKET_OK)
        return ROVER_ERR_STEP;
    size_t size = PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS;
    if (from == CONVOY_CLIENT)
        return convoy_link_write(link, wire, size);
    net_status_t sent = net_send(link->ends[from], link->host_peer, wire, size);
    return sent == NET_OK ? ROVER_OK : ROVER_ERR_STEP;
}

static rover_status_t convoy_link_route(convoy_link_t *link, size_t from,
                                        const net_event_t *event)
{
    assert(link && event && event->size && from < CONVOY_ENDS);
    if (link->session.phase != HANDSHAKE_OPEN)
        return ROVER_OK; /* A lost confirmation can delay the client. */
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    packet_identity_t id = from == CONVOY_HOST ? link->session.identity : link->identity;
    packet_status_t status = packet_frame(&reader, &message, &ack, id);
    if (status != PACKET_OK)
        return ROVER_ERR_STEP;
    if (from == CONVOY_HOST)
        return convoy_link_accept(link, &message);
    (void)packet_confirm(&link->guide, &ack, link->now_ms);
    return ROVER_OK;
}

static rover_status_t convoy_link_accept(convoy_link_t *link, const packet_message_t *message)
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
            return ROVER_ERR_STEP;
    }
    if (!link->ready && link->fragments.size == CONVOY_GUIDE_BYTES && !link->fragments.active) {
        rover_status_t decoded = convoy_link_decode(link);
        if (decoded != ROVER_OK)
            return decoded;
    }
    return convoy_link_guide(link, CONVOY_CLIENT, &(packet_message_t){0});
}

static rover_status_t convoy_link_decode(convoy_link_t *link)
{
    assert(link && link->fragments.size == CONVOY_GUIDE_BYTES);
    packet_stream_t stream = packet_reader(link->storage, sizeof(link->storage));
    for (size_t i = 0; i < CONVOY_POINTS; i++) {
        packet_status_t status = packet_unit_vector(&stream, &link->directions[i]);
        if (status != PACKET_OK)
            return ROVER_ERR_STEP;
        status = packet_quaternion(&stream, &link->rotations[i]);
        if (status != PACKET_OK)
            return ROVER_ERR_STEP;
    }
    link->ready = true;
    return ROVER_OK;
}

static rover_status_t convoy_link_control(convoy_link_t *link, const net_event_t *event)
{
    assert(link && event && event->size);
    uint8_t wire[SERVER_CONTROL_BYTES] = {PACKET_CONTROL};
    handshake_datagram_t packet = {.peer = event->peer, .now_ms = link->now_ms,
        .data = event->bytes + PACKET_ROUTE_BYTES, .size = event->size - PACKET_ROUTE_BYTES};
    handshake_status_t status = handshake_receive(&link->session, wire + PACKET_ROUTE_BYTES,
                                                  NULL, packet);
    if (status == HANDSHAKE_REPLY)
        return convoy_link_write(link, wire, sizeof(wire));
    return status == HANDSHAKE_OK || status == HANDSHAKE_IGNORED ? ROVER_OK : ROVER_ERR_STEP;
}

static rover_status_t convoy_link_write(convoy_link_t *link, const uint8_t *wire, size_t size)
{
    assert(link && wire && size);
    packet_status_t status = packet_budget_charge(&link->budget, link->now_ms, size);
    if (status != PACKET_OK)
        return ROVER_ERR_STEP;
    link->bytes += size;
    net_status_t sent = net_send(link->ends[CONVOY_CLIENT], link->session.peer, wire, size);
    return sent == NET_OK ? ROVER_OK : ROVER_ERR_STEP;
}
