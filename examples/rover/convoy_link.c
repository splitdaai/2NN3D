/* convoy_link.c: a loopback client session and the host's reliable driving guide. */

#include <assert.h>

#include "convoy_link.h"

enum {
    CONVOY_DELAY_MS = 40,
    CONVOY_RETRY_MS = 180,
    CONVOY_LOSS = NET_RATE_SCALE / 10,
    CONVOY_BYTES_PER_S = 16384
};
const float CONVOY_PI = 3.14159265f;

/* Encode one circuit and queue it on the host's reliable route. */
static rover_status_t convoy_link_queue(convoy_link_t *link);
/* Send the host's next due guide piece, if any. */
static rover_status_t convoy_link_guide(convoy_link_t *link);
/* Publish the received guide only after decoding every entry. */
static rover_status_t convoy_link_decode(convoy_link_t *link, delivery_payload_t guide);

rover_status_t convoy_link_init(convoy_link_t *link, uint32_t seed)
{
    if (!link)
        return ROVER_ERR_ARG;
    net_loop_config_t cfg = {.seed = seed, .loss = CONVOY_LOSS, .delay_ms = CONVOY_DELAY_MS};
    net_status_t opened = net_loop_create(link->ends, &cfg);
    if (opened != NET_OK)
        return ROVER_ERR_BOOT;
    client_cfg_t client = {
        .net = link->ends[CONVOY_CLIENT], .game = link->identity, .nonce = seed,
        .storage = link->storage, .capacity = sizeof(link->storage),
        .transfer_ms = HANDSHAKE_TIMEOUT_MS, .retry_ms = CONVOY_RETRY_MS,
        .bytes_per_s = CONVOY_BYTES_PER_S
    };
    client_status_t started = client_init(&link->client, &client);
    if (started != CLIENT_OK)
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
    client_status_t advanced = client_advance(&link->client, now_ms);
    if (advanced != CLIENT_OK)
        return ROVER_ERR_STEP;
    return convoy_link_guide(link);
}

rover_status_t convoy_link_host(convoy_link_t *link, server_t *server, void *context,
                                const net_event_t *event)
{
    if (!link || !server || !context || !event)
        return ROVER_ERR_ARG;
    if (event->kind == NET_CONNECTED)
        link->host_peer = event->peer;
    if (event->kind == NET_DATAGRAM && event->size && event->bytes[0] == CLIENT_RELIABLE) {
        delivery_session_t session = {.identity = link->identity, .now_ms = link->now_ms};
        delivery_status_t read = delivery_read(&link->guide, event, session);
        return read == DELIVERY_OK ? ROVER_OK : ROVER_ERR_STEP;
    }
    server_source_t source = {.endpoint = link->ends[CONVOY_HOST], .data = context};
    server_status_t result = server_receive(server, source, event);
    return result == SERVER_OK || result == SERVER_IGNORED ? ROVER_OK : ROVER_ERR_STEP;
}

rover_status_t convoy_link_read(convoy_link_t *link, packet_message_t *out,
                                const net_event_t *event)
{
    if (!link || !out || !event)
        return ROVER_ERR_ARG;
    client_status_t status = client_receive(&link->client, out, event);
    return status == CLIENT_OK || status == CLIENT_IGNORED ? ROVER_OK : ROVER_ERR_STEP;
}

rover_status_t convoy_link_update(convoy_link_t *link)
{
    if (!link)
        return ROVER_ERR_ARG;
    delivery_payload_t guide = {0};
    client_status_t status = client_take(&link->client, &guide);
    if (status == CLIENT_EMPTY)
        return ROVER_OK;
    return status == CLIENT_OK ? convoy_link_decode(link, guide) : ROVER_ERR_STEP;
}

rover_status_t convoy_link_send(convoy_link_t *link, const packet_message_t *message)
{
    if (!link || !message)
        return ROVER_ERR_ARG;
    delivery_payload_t payload = {.bytes = message->data, .size = message->size};
    client_status_t sent = client_send(&link->client, payload);
    return sent == CLIENT_OK ? ROVER_OK : ROVER_ERR_STEP;
}

void convoy_link_measure(convoy_link_t *link)
{
    if (!link)
        return;
    client_stats_t stats = client_stats(&link->client);
    uint64_t total = stats.sent_bytes + stats.received_bytes;
    link->bytes_per_s = (size_t)(total - link->measured);
    link->measured = total;
}

static rover_status_t convoy_link_queue(convoy_link_t *link)
{
    assert(link);
    packet_stream_t stream = packet_writer(link->outgoing, sizeof(link->outgoing));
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
    delivery_cfg_t cfg = {
        .transfer_ms = HANDSHAKE_TIMEOUT_MS, .retry_ms = CONVOY_RETRY_MS, .route = CLIENT_RELIABLE
    };
    delivery_status_t queued = delivery_init(&link->guide, cfg);
    if (queued != DELIVERY_OK)
        return ROVER_ERR_BOOT;
    delivery_payload_t guide = {.bytes = link->outgoing, .size = sizeof(link->outgoing)};
    queued = delivery_send(&link->guide, guide);
    return queued == DELIVERY_OK ? ROVER_OK : ROVER_ERR_BOOT;
}

static rover_status_t convoy_link_guide(convoy_link_t *link)
{
    assert(link);
    if (!link->identity.salt)
        return ROVER_OK;
    delivery_session_t session = {.identity = link->identity, .now_ms = link->now_ms};
    delivery_frame_t frame = {0};
    delivery_status_t due = delivery_write(&link->guide, &frame, session);
    if (due == DELIVERY_EMPTY)
        return ROVER_OK;
    if (due != DELIVERY_OK)
        return ROVER_ERR_STEP;
    net_status_t sent = net_send(link->ends[CONVOY_HOST], link->host_peer, frame.bytes,
                                 frame.size);
    return sent == NET_OK ? ROVER_OK : ROVER_ERR_STEP;
}

static rover_status_t convoy_link_decode(convoy_link_t *link, delivery_payload_t guide)
{
    assert(link && guide.bytes);
    if (link->ready || guide.size != CONVOY_GUIDE_BYTES)
        return ROVER_ERR_STEP;
    packet_stream_t stream = packet_reader(guide.bytes, guide.size);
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
