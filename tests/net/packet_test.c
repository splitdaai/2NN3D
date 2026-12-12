/* Shared deterministic fixtures for the packet transport tests. */
#include "packet_test.h"

uint32_t packet_test_draw(uint32_t *seed)
{
    const uint32_t multiplier = UINT32_C(1664525);
    const uint32_t increment = UINT32_C(1013904223);
    *seed = *seed * multiplier + increment;
    return *seed;
}

net_loop_config_t packet_test_config(uint32_t seed, uint32_t loss, bool disorder)
{
    enum { DUPLICATE = 2500, REORDER = 4000, REORDER_MS = 9, JITTER_MS = 3 };
    net_loop_config_t config = {.seed = seed, .loss = loss, .delay_ms = TEST_DELAY_MS};
    if (disorder) {
        config.duplicate = DUPLICATE;
        config.reorder = REORDER;
        config.reorder_ms = REORDER_MS;
        config.jitter_ms = JITTER_MS;
    }
    return config;
}

void packet_test_open(packet_test_endpoint_t ends[TEST_SIDES], const net_loop_config_t *config)
{
    net_t *pair[TEST_SIDES] = {0};
    CHECK(net_loop_create(pair, config) == NET_OK);
    for (size_t i = 0; i < TEST_SIDES; i++) {
        net_event_t event = {0};
        CHECK(net_poll(pair[i], &event) == NET_OK && event.kind == NET_CONNECTED);
        ends[i] = (packet_test_endpoint_t){.net = pair[i], .peer = event.peer};
    }
}

bool packet_test_poll(net_t *net, net_event_t *event)
{
    net_status_t status = net_poll(net, event);
    CHECK(status == NET_EMPTY || (status == NET_OK && event->kind == NET_DATAGRAM));
    return status == NET_OK;
}

void packet_test_send(packet_test_endpoint_t end, packet_identity_t identity,
                      packet_message_t message, packet_ack_t ack)
{
    uint8_t data[PACKET_BYTES] = {0};
    packet_stream_t stream = packet_writer(data, sizeof(data));
    CHECK(packet_frame(&stream, &message, &ack, identity) == PACKET_OK);
    net_status_t status = net_send(end.net, end.peer, data, stream.position / PACKET_BYTE_BITS);
    CHECK(status == NET_OK || status == NET_DROPPED);
}

void packet_test_confirm(packet_tx_t *tx, net_t *net, packet_identity_t identity,
                         uint64_t now_ms)
{
    net_event_t event = {0};
    while (packet_test_poll(net, &event)) {
        packet_stream_t stream = packet_reader(event.bytes, event.size);
        packet_ack_t ack = {0};
        packet_message_t message = {0};
        CHECK(packet_frame(&stream, &message, &ack, identity) == PACKET_OK);
        CHECK(message.size == 0 && ack.valid);
        size_t pending = (uint16_t)(tx->next - tx->first);
        CHECK(packet_confirm(tx, &ack, now_ms) <= pending);
    }
}
