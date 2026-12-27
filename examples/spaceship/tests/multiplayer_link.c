/* multiplayer_link.c: handshake, reliable flight guide and measured input traffic. */

#include <assert.h>

#include "multiplayer_link.h"

enum {
    FLIGHT_DELAY_MS = 40,
    FLIGHT_RETRY_MS = 180,
    FLIGHT_LOSS = NET_RATE_SCALE / 10,
    FLIGHT_BYTES_PER_S = 16384
};
static const float FLIGHT_ALIGNMENT = 0.999f;
static const float FLIGHT_PI = 3.14159265f;

/* Encode one circuit in a dedicated reliable window. */
static link_status_t flight_link_queue(flight_link_t *link);
/* Submit the next reliable host frame once a seat has been assigned. */
static link_status_t flight_link_retry(flight_link_t *link);

/* Verify and publish every direction in a completed flight guide. */
static link_status_t flight_link_decode(flight_link_t *link, delivery_payload_t payload);

link_status_t flight_link_init(flight_link_t *link, uint32_t seed)
{
    net_loop_config_t cfg = {.seed = seed, .loss = FLIGHT_LOSS, .delay_ms = FLIGHT_DELAY_MS};
    if (net_loop_create(link->ends, &cfg) != NET_OK)
        return LINK_ERR_BOOT;
    client_cfg_t client = {
        .net = link->ends[FLIGHT_CLIENT], .game = link->identity, .nonce = seed,
        .storage = link->storage, .capacity = sizeof(link->storage),
        .transfer_ms = HANDSHAKE_TIMEOUT_MS, .retry_ms = FLIGHT_RETRY_MS,
        .bytes_per_s = FLIGHT_BYTES_PER_S
    };
    if (client_init(&link->client, &client) != CLIENT_OK)
        return LINK_ERR_BOOT;
    return flight_link_queue(link);
}

void flight_link_deinit(flight_link_t *link)
{
    for (size_t i = 0; i < FLIGHT_ENDS; ++i) {
        net_destroy(link->ends[i]);
        link->ends[i] = NULL;
    }
}

link_status_t flight_link_advance(flight_link_t *link, uint64_t now_ms)
{
    if (now_ms < link->now_ms || now_ms - link->now_ms > UINT32_MAX)
        return LINK_ERR_ARG;
    uint32_t delta = (uint32_t)(now_ms - link->now_ms);
    link->now_ms = now_ms;
    if (net_loop_advance(link->ends[FLIGHT_CLIENT], delta) != NET_OK ||
        client_advance(&link->client, now_ms) != CLIENT_OK)
        return LINK_ERR_STEP;
    return flight_link_retry(link);
}

link_status_t flight_link_host(flight_link_t *link, server_t *server, void *context,
                                const net_event_t *event)
{
    if (event->kind == NET_CONNECTED)
        link->host_peer = event->peer;
    if (event->kind == NET_DATAGRAM && event->size && event->bytes[0] == CLIENT_RELIABLE) {
        delivery_session_t session = {.identity = link->identity, .now_ms = link->now_ms};
        delivery_status_t status = delivery_read(&link->guide, event, session);
        return status == DELIVERY_OK ? LINK_OK : LINK_ERR_STEP;
    }
    server_source_t source = {.endpoint = link->ends[FLIGHT_HOST], .data = context};
    server_status_t status = server_receive(server, source, event);
    return status == SERVER_OK || status == SERVER_IGNORED ? LINK_OK : LINK_ERR_STEP;
}

link_status_t flight_link_read(flight_link_t *link, packet_message_t *out,
                                const net_event_t *event)
{
    client_status_t status = client_receive(&link->client, out, event);
    if (status != CLIENT_OK && status != CLIENT_IGNORED)
        return LINK_ERR_STEP;
    delivery_payload_t payload = {0};
    status = client_take(&link->client, &payload);
    if (status == CLIENT_EMPTY)
        return LINK_OK;
    return status == CLIENT_OK ? flight_link_decode(link, payload) : LINK_ERR_STEP;
}

link_status_t flight_link_send(flight_link_t *link, packet_message_t *message)
{
    delivery_payload_t input = {.bytes = message->data, .size = message->size};
    return client_send(&link->client, input) == CLIENT_OK ? LINK_OK : LINK_ERR_STEP;
}

static link_status_t flight_link_retry(flight_link_t *link)
{
    if (!link->identity.salt)
        return LINK_OK;
    delivery_session_t session = {.identity = link->identity, .now_ms = link->now_ms};
    delivery_frame_t frame;
    delivery_status_t status = delivery_write(&link->guide, &frame, session);
    if (status == DELIVERY_EMPTY)
        return LINK_OK;
    if (status != DELIVERY_OK)
        return LINK_ERR_STEP;
    net_status_t sent = net_send(link->ends[FLIGHT_HOST], link->host_peer, frame.bytes,
                                 frame.size);
    return sent == NET_OK ? LINK_OK : LINK_ERR_STEP;
}

static link_status_t flight_link_queue(flight_link_t *link)
{
    packet_stream_t stream = packet_writer(link->outgoing, sizeof(link->outgoing));
    const float turn_rad = FLIGHT_PI + FLIGHT_PI;
    for (size_t i = 0; i < FLIGHT_POINTS; i++) {
        float yaw = turn_rad * (float)i / (float)FLIGHT_POINTS;
        quat_t rotation = quat_from_euler(vec_make(0, yaw, 0));
        vec3_t direction = mat_forward(quat_matrix(rotation));
        packet_status_t status = packet_unit_vector(&stream, &direction);
        if (status != PACKET_OK)
            return LINK_ERR_BOOT;
        status = packet_quaternion(&stream, &rotation);
        if (status != PACKET_OK)
            return LINK_ERR_BOOT;
    }
    delivery_cfg_t cfg = {
        .transfer_ms = HANDSHAKE_TIMEOUT_MS, .retry_ms = FLIGHT_RETRY_MS, .route = CLIENT_RELIABLE
    };
    if (delivery_init(&link->guide, cfg) != DELIVERY_OK)
        return LINK_ERR_BOOT;
    delivery_payload_t guide = {.bytes = link->outgoing, .size = sizeof(link->outgoing)};
    return delivery_send(&link->guide, guide) == DELIVERY_OK ? LINK_OK : LINK_ERR_BOOT;
}

static link_status_t flight_link_decode(flight_link_t *link, delivery_payload_t payload)
{
    if (link->ready || payload.size != FLIGHT_GUIDE_BYTES)
        return LINK_ERR_STEP;
    packet_stream_t stream = packet_reader(payload.bytes, payload.size);
    for (size_t i = 0; i < FLIGHT_POINTS; i++) {
        packet_status_t status = packet_unit_vector(&stream, &link->directions[i]);
        if (status != PACKET_OK)
            return LINK_ERR_STEP;
        quat_t rotation = {0};
        status = packet_quaternion(&stream, &rotation);
        if (status != PACKET_OK)
            return LINK_ERR_STEP;
        vec3_t facing = mat_forward(quat_matrix(rotation));
        if (vec_dot(facing, link->directions[i]) < FLIGHT_ALIGNMENT)
            return LINK_ERR_STEP;
    }
    link->ready = true;
    return LINK_OK;
}
