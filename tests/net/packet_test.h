#ifndef NN_PACKET_TEST_H
#define NN_PACKET_TEST_H

#include <stdio.h>
#include <stdlib.h>

#include "nn3d/net.h"
#include "nn3d/packet.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL %s line %d: %s\n", __FILE__, __LINE__, #expr); \
    exit(EXIT_FAILURE); \
} } while (0)

enum {
    TEST_CLIENT,
    TEST_SERVER,
    TEST_SIDES,
    TEST_SEED = 145,
    TEST_DELAY_MS = 5,
    TEST_RETRY_MS = 40,
    TEST_LOSS_20 = 2000,
    TEST_LOSS_50 = 5000,
    TEST_PERCENT = 100,
    TEST_HIGH_SHIFT = PACKET_WORD_BITS - PACKET_BYTE_BITS
};

typedef struct {
    net_t *net;
    net_peer_t peer;
} packet_test_endpoint_t;

/* Advance the fixed fixture generator by one draw. */
uint32_t packet_test_draw(uint32_t *seed);

/* Shared loopback conditions for the ordered and fragmented delivery tests. */
net_loop_config_t packet_test_config(uint32_t seed, uint32_t loss, bool disorder);

/* Open both ends and consume their connection events. */
void packet_test_open(packet_test_endpoint_t ends[TEST_SIDES], const net_loop_config_t *config);

/* Drain only datagrams. Require an empty queue at the end of each batch. */
bool packet_test_poll(net_t *net, net_event_t *event);

/* Send one data packet or ack-only reply through the unmodified simulator. */
void packet_test_send(packet_test_endpoint_t end, packet_identity_t identity,
                      packet_message_t message, packet_ack_t ack);

/* Drain ack-only replies and check the number of pending messages they retire. */
void packet_test_confirm(packet_tx_t *tx, net_t *net, packet_identity_t identity,
                         uint64_t now_ms);

#endif
