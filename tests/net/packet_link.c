/* Routed control and data on a shared link with independent acknowledgement windows. */
#include <stdio.h>
#include <stdlib.h>

#include "nn3d/handshake.h"
#include "packet_test.h"

enum { FIRST = 65408, COUNT = 1024, STEP_MS = 10, DRAIN_MS = 100, PAYLOAD = 2 };

enum {
    LINK_SEED = 711,
    LOSS = 3000,
    DUPLICATE = 1500,
    REORDER = 3500,
    DELAY_MS = 10,
    JITTER_MS = 5,
    REORDER_MS = 60,
    NONCE = 42,
    PROTOCOL = 71,
    VERSION = 1
};
enum { FIRST_CHANNEL = 1, CHANNELS = 2, CONTROL_BYTES = PACKET_ROUTE_BYTES + HANDSHAKE_BYTES };
static const packet_identity_t ID = {.protocol = PROTOCOL, .version = VERSION, .salt = 42};

typedef struct {
    net_t *net;
    net_peer_t peer;
    handshake_t session;
    packet_ack_t ack;
    packet_loss_t loss;
    bool seen[COUNT];
    uint32_t sent;
    uint32_t retired;
    uint32_t missed;
    uint32_t latest;
    uint32_t duplicates;
    uint32_t reordered;
} endpoint_t;

/* The two full-size channels stay off the WebAssembly stack. */
static packet_tx_t channels_tx[CHANNELS];
static packet_rx_t channels_rx[CHANNELS];

/* Open both ends of one simulated transport. */
static void link_open_pair(endpoint_t ends[TEST_SIDES], const net_loop_config_t *config);
/* Report delivered and missed data after both ends finish sending. */
static void link_results(const endpoint_t *endpoint, uint32_t index);
/* Compare the retirement counters to the peer's direct receipt history. */
static void link_retire(endpoint_t *endpoint, const endpoint_t *other, packet_ack_t feedback);
/* One route byte precedes each frame, including empty ACKs. */
static void link_send_routed(const endpoint_t *e, uint8_t channel,
                             packet_message_t message, packet_ack_t ack);
/* Validate the route before accessing either of the two independent windows. */
static size_t link_read_routed(packet_message_t *message, packet_ack_t *ack,
                               const net_event_t *event);
/* Return identical ACKs over distinct channels and retire only the indicated window. */
static void link_reply_both(endpoint_t ends[TEST_SIDES], packet_tx_t *tx,
                            const packet_rx_t *rx);
/* Confirm independent sequence zeroes with indistinguishable inner ACKs, in reverse order. */
static void link_test_routes(void);
/* Deterministic test fixture only. */
static uint64_t link_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued);
/* Send one distinct sequence with a payload index and piggyback the reverse receipt map. */
static void link_send_data(endpoint_t *e);
/* Verify each retirement against the other endpoint's independent arrival log. */
static void link_receive_data(endpoint_t *e, const endpoint_t *other,
                              const net_event_t *event, uint64_t now);
/* Drain one endpoint and service session setup, retries and keepalives on the same link. */
static void link_pump(endpoint_t *e, const endpoint_t *other, const handshake_server_t *config,
                      uint64_t now);

/* Decode a control datagram and return at most one reply on the same carrier. */
static void link_control(endpoint_t *e, const net_event_t *event,
                         const handshake_server_t *config, uint64_t now);

int main(void)
{
    link_test_routes();
    /* A datagram is delayed at most eight sends. Keep reordering inside the ack history. */
    net_loop_config_t link = {
        .seed = LINK_SEED, .loss = LOSS, .duplicate = DUPLICATE, .reorder = REORDER,
        .delay_ms = DELAY_MS, .jitter_ms = JITTER_MS, .reorder_ms = REORDER_MS
    };
    endpoint_t ends[TEST_SIDES] = {0};
    link_open_pair(ends, &link);
    uint64_t key = UINT64_C(0xB2C4321148962201);
    handshake_server_t config = {
        .game = {.protocol = PROTOCOL, .version = VERSION}, .cookie = link_cookie, .context = &key
    };
    endpoint_t *client = &ends[TEST_CLIENT];
    endpoint_t *server = &ends[TEST_SERVER];
    handshake_connect_t connect = {.game = config.game, .peer = client->peer, .nonce = NONCE};
    CHECK(handshake_init(&client->session, connect, 0) == HANDSHAKE_OK);
    uint64_t limit = HANDSHAKE_TIMEOUT_MS + COUNT * STEP_MS + DRAIN_MS;
    for (uint64_t now = 0; now <= limit; now += STEP_MS) {
        link_pump(client, server, NULL, now);
        link_pump(server, client, &config, now);
        if (client->session.phase == HANDSHAKE_OPEN && server->session.phase == HANDSHAKE_OPEN &&
            client->sent < COUNT) {
            link_send_data(client);
            link_send_data(server);
        }
        CHECK(net_loop_advance(client->net, STEP_MS) == NET_OK);
    }
    for (uint32_t i = 0; i < TEST_SIDES; i++) {
        link_results(&ends[i], i);
        net_destroy(ends[i].net);
    }
    return EXIT_SUCCESS;
}

static void link_open_pair(endpoint_t ends[TEST_SIDES], const net_loop_config_t *config)
{
    packet_test_endpoint_t pair[TEST_SIDES] = {0};
    packet_test_open(pair, config);
    for (size_t i = 0; i < TEST_SIDES; i++) {
        ends[i].net = pair[i].net;
        ends[i].peer = pair[i].peer;
        ends[i].loss.first = FIRST;
    }
}

static void link_results(const endpoint_t *endpoint, uint32_t index)
{
    CHECK(endpoint->session.phase == HANDSHAKE_OPEN && endpoint->session.identity.salt != 0);
    CHECK(endpoint->sent == COUNT && endpoint->duplicates && endpoint->reordered);
    CHECK(endpoint->retired > COUNT - 2 * PACKET_ACK_BITS);
    CHECK(endpoint->missed && endpoint->missed < endpoint->retired);
    CHECK(packet_loss_fraction(&endpoint->loss) == (double)endpoint->missed / endpoint->retired);
    printf("PASS link %u, %u/%u aged sends missed, %u duplicates, %u reordered\n",
           (unsigned)index, (unsigned)endpoint->missed, (unsigned)endpoint->retired,
           (unsigned)endpoint->duplicates, (unsigned)endpoint->reordered);
}

static uint64_t link_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued)
{
    return *(const uint64_t *)context ^ peer.id ^ nonce ^ issued;
}

static void link_send_data(endpoint_t *e)
{
    uint32_t index = e->sent;
    e->sent++;
    packet_message_t message = {
        .sequence = (uint16_t)(FIRST + index), .size = PAYLOAD,
        .data = {(uint8_t)index, (uint8_t)(index >> PACKET_BYTE_BITS)}
    };
    link_send_routed(e, FIRST_CHANNEL, message, e->ack);
}

static void link_receive_data(endpoint_t *e, const endpoint_t *other,
                              const net_event_t *event, uint64_t now)
{
    packet_message_t message = {0};
    packet_ack_t feedback = {0};
    packet_identity_t wrong = e->session.identity;
    wrong.salt ^= 1;
    const uint8_t *frame = event->bytes + PACKET_ROUTE_BYTES;
    size_t size = event->size - PACKET_ROUTE_BYTES;
    packet_stream_t in = packet_reader(frame, size);
    CHECK(packet_frame(&in, &message, &feedback, wrong) == PACKET_ERR_IDENTITY);
    in = packet_reader(frame, size);
    CHECK(packet_frame(&in, &message, &feedback, e->session.identity) == PACKET_OK);
    CHECK(handshake_activity(&e->session, event->peer, e->session.identity, now));
    CHECK(message.size == PAYLOAD);
    uint32_t index = message.data[0] | ((uint32_t)message.data[1] << PACKET_BYTE_BITS);
    CHECK(index < other->sent && message.sequence == (uint16_t)(FIRST + index));
    if (e->seen[index])
        e->duplicates++;
    else if (index < e->latest)
        e->reordered++;
    if (index > e->latest)
        e->latest = index;
    CHECK(packet_record(&e->ack, message.sequence) == !e->seen[index]);
    e->seen[index] = true;

    if (feedback.valid)
        link_retire(e, other, feedback);
}

static void link_retire(endpoint_t *endpoint, const endpoint_t *other, packet_ack_t feedback)
{
    uint32_t newest = (uint16_t)(feedback.latest - FIRST);
    CHECK(newest < endpoint->sent && other->seen[newest]);
    CHECK(packet_loss_update(&endpoint->loss, &feedback, (uint16_t)(FIRST + endpoint->sent)));
    /* Exclude the newest receipt and its still-provisional 32 predecessors. */
    while (endpoint->retired + PACKET_ACK_BITS < newest) {
        if (!other->seen[endpoint->retired])
            endpoint->missed++;
        endpoint->retired++;
    }
    CHECK(endpoint->loss.evaluated == endpoint->retired);
    CHECK(endpoint->loss.missed == endpoint->missed);
    CHECK(endpoint->loss.first == (uint16_t)(FIRST + endpoint->retired));
}

static void link_control(endpoint_t *e, const net_event_t *event,
                         const handshake_server_t *config, uint64_t now)
{
    uint8_t control[CONTROL_BYTES] = {PACKET_CONTROL};
    uint8_t *body = control + PACKET_ROUTE_BYTES;
    CHECK(event->bytes[0] == PACKET_CONTROL);
    handshake_datagram_t datagram = {
        .peer = event->peer, .now_ms = now, .data = event->bytes + PACKET_ROUTE_BYTES,
        .size = event->size - PACKET_ROUTE_BYTES
    };
    handshake_status_t status = handshake_receive(&e->session, body, config, datagram);
    CHECK(status == HANDSHAKE_OK || status == HANDSHAKE_REPLY || status == HANDSHAKE_IGNORED);
    if (status == HANDSHAKE_REPLY)
        CHECK(net_send(e->net, event->peer, control, sizeof(control)) == NET_OK);
}

static void link_pump(endpoint_t *e, const endpoint_t *other, const handshake_server_t *config,
                      uint64_t now)
{
    net_event_t event = {0};
    while (packet_test_poll(e->net, &event)) {
        CHECK(event.size >= PACKET_ROUTE_BYTES);
        if (event.bytes[0] == FIRST_CHANNEL) {
            link_receive_data(e, other, &event, now);
            continue;
        }
        link_control(e, &event, config, now);
    }
    uint8_t control[CONTROL_BYTES] = {PACKET_CONTROL};
    if (handshake_poll(&e->session, control + PACKET_ROUTE_BYTES, now))
        CHECK(net_send(e->net, e->peer, control, sizeof(control)) == NET_OK);
}

static void link_send_routed(const endpoint_t *e, uint8_t channel,
                             packet_message_t message, packet_ack_t ack)
{
    uint8_t bytes[PACKET_ROUTED_BYTES] = {channel};
    packet_stream_t out = packet_writer(bytes + PACKET_ROUTE_BYTES, PACKET_BYTES);
    CHECK(packet_frame(&out, &message, &ack, e->session.identity) == PACKET_OK);
    size_t size = PACKET_ROUTE_BYTES + PACKET_HEADER_BYTES + message.size;
    CHECK(net_send(e->net, e->peer, bytes, size) == NET_OK);
}

static size_t link_read_routed(packet_message_t *message, packet_ack_t *ack,
                               const net_event_t *event)
{
    CHECK(event->kind == NET_DATAGRAM && event->size >= PACKET_ROUTE_BYTES);
    uint8_t channel = event->bytes[0];
    CHECK(channel >= FIRST_CHANNEL && channel < FIRST_CHANNEL + CHANNELS);
    packet_stream_t in = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                       event->size - PACKET_ROUTE_BYTES);
    CHECK(packet_frame(&in, message, ack, ID) == PACKET_OK);
    return (size_t)(channel - FIRST_CHANNEL);
}

static void link_test_routes(void)
{
    net_loop_config_t config = {.seed = 1};
    endpoint_t ends[TEST_SIDES] = {0};
    net_event_t event = {0};
    link_open_pair(ends, &config);
    for (size_t i = 0; i < TEST_SIDES; i++)
        ends[i].session.identity = ID;
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    for (uint32_t i = 0; i < CHANNELS; i++) {
        uint8_t payload[PACKET_PAYLOAD] = {(uint8_t)i};
        CHECK(packet_enqueue(&channels_tx[i], payload, sizeof(payload)) == PACKET_OK);
        CHECK(packet_due(&channels_tx[i], &message, 0, STEP_MS) && message.sequence == 0);
        link_send_routed(&ends[0], (uint8_t)(FIRST_CHANNEL + i), message, ack);
    }
    CHECK(net_loop_advance(ends[0].net, STEP_MS) == NET_OK);
    for (uint32_t i = 0; i < CHANNELS; i++) {
        CHECK(net_poll(ends[1].net, &event) == NET_OK && event.size == PACKET_ROUTED_BYTES);
        size_t route = link_read_routed(&message, &ack, &event);
        CHECK(message.size == PACKET_PAYLOAD && message.data[0] == route && !ack.valid);
        CHECK(packet_accept(&channels_rx[route], &message));
        CHECK(packet_pop(&channels_rx[route], &message));
    }
    link_reply_both(ends, channels_tx, channels_rx);
    net_destroy(ends[0].net);
    net_destroy(ends[1].net);
    puts("PASS separate ACK-only replies on two channels of one peer");
}

static void link_reply_both(endpoint_t ends[TEST_SIDES], packet_tx_t *tx,
                            const packet_rx_t *rx)
{
    net_event_t event = {0};
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    for (uint32_t i = CHANNELS; i > 0; i--)
        link_send_routed(&ends[1], (uint8_t)(FIRST_CHANNEL + i - 1),
                    (packet_message_t){0}, rx[i - 1].ack);
    CHECK(net_loop_advance(ends[0].net, STEP_MS) == NET_OK);
    for (uint32_t i = CHANNELS; i > 0; i--) {
        CHECK(net_poll(ends[0].net, &event) == NET_OK);
        CHECK(event.size == PACKET_ROUTE_BYTES + PACKET_HEADER_BYTES);
        size_t route = link_read_routed(&message, &ack, &event);
        CHECK(route == i - 1 && message.size == 0 && ack.valid && ack.latest == 0);
        CHECK(packet_confirm(&tx[route], &ack, 2 * STEP_MS) == 1);
        CHECK(tx[route].first == tx[route].next);
        if (i > 1)
            CHECK(tx[0].first != tx[0].next);
    }
}
