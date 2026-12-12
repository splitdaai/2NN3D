/* Control framing, stateless admission and session lifetime tests. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/handshake.h"
#include "packet_test.h"

enum {
    RUNS = 64,
    STEP_MS = 10,
    DATA_RUNS = 1000,
    KIND_OFFSET = 13,
    SALT_OFFSET = 16,
    LOSS = 3000,
    DELAY_MS = 20,
    JITTER_MS = 5,
    DUPLICATE = 2000,
    REORDER = 3000,
    REORDER_MS = 120,
    TIMEOUT_PERIODS = 2
};
static const uint64_t START = UINT64_C(1) << 40;
static const uint32_t SEED_STRIDE = UINT32_C(2654435761);
static const packet_identity_t GAME = {.protocol = 0x04030201, .version = 0x100F};
static const uint64_t NONCE = UINT64_C(0x0C0B0A0908070605);
static const net_peer_t SOURCE = {.id = 1};
static const net_peer_t OTHER = {.id = 2};

/* Test fixture only. Make changes to each input observable, with zero reserved for failure. */
static uint64_t handshake_test_cookie(void *context, net_peer_t peer, uint64_t nonce,
                                      uint64_t issued);
/* Read one canonical message, then verify the other two codec passes against these bytes. */
static handshake_message_t handshake_test_decode(const uint8_t *bytes, handshake_kind_t kind);
/* Check fixed wire layout, lengths, reserved values and preservation on failure. */
static void handshake_test_codec(void);
/* Describe one complete control message from the usual peer. */
static handshake_datagram_t handshake_test_arrival(const uint8_t *data, uint64_t now);
/* Check client requests and retries, before admission. */
static void handshake_test_request(handshake_t *client, uint8_t *bytes);
/* Reuse one still-idle session for several peers, every input length and sample bytes. */
static void handshake_test_challenge(handshake_t *server, uint8_t *out,
                                     const handshake_server_t *config, const uint8_t *bytes);
/* Check each response bit, the sender and the admission deadline. */
static void handshake_test_tamper(handshake_t *server, const handshake_server_t *config,
                                  const uint8_t *response);
/* Lose the first confirmation, then recover without resetting the server's idle timer. */
static void handshake_test_confirm(handshake_t *client, handshake_t *server, uint8_t *reply,
                                   const uint8_t *response);
/* Establish a pair manually with distinct clocks, tampering and a lost confirmation. */
static void handshake_test_establish(handshake_t *client, handshake_t *server);
/* Verify the established identity works with existing data frames and the idle timer. */
static void handshake_test_lifetime(void);
/* Require monotonic timestamps up to and including the final representable timeout. */
static void handshake_test_clock_edge(void);
/* Drain one side of the link and check the established phase. */
static void handshake_test_tick(handshake_t *session, packet_test_endpoint_t end,
                                const handshake_server_t *config, uint64_t now);
/* Drop the first two disconnects and receive the last twice. */
static void handshake_test_close(void);
/* Simulate both endpoints through admission and several seconds of idle traffic. */
static void handshake_test_loop(uint32_t seed, uint32_t loss);

int main(void)
{
    handshake_test_codec();
    handshake_test_lifetime();
    handshake_test_clock_edge();
    handshake_test_close();
    puts("PASS handshake wire, stateless admission, identity, timeout and disconnect");
    handshake_test_loop(1, 0);
    for (uint32_t i = 1; i <= RUNS; i++)
        handshake_test_loop(i * SEED_STRIDE, LOSS);
    printf("PASS loopback, %d seeds at 30%% loss with duplication and reordering\n", RUNS);
    return EXIT_SUCCESS;
}

static uint64_t handshake_test_cookie(void *context, net_peer_t peer, uint64_t nonce,
                                      uint64_t issued)
{
    uint64_t key = *(const uint64_t *)context;
    return key ? key ^ peer.id ^ nonce ^ issued : 0;
}

static handshake_message_t handshake_test_decode(const uint8_t *bytes, handshake_kind_t kind)
{
    handshake_message_t message = {0};
    packet_stream_t in = packet_reader(bytes, HANDSHAKE_BYTES);
    CHECK(handshake_message(&in, &message) == HANDSHAKE_OK && message.kind == kind);
    CHECK(in.position == HANDSHAKE_BYTES * PACKET_BYTE_BITS);
    packet_stream_t measure = packet_measure();
    CHECK(handshake_message(&measure, &message) == HANDSHAKE_OK && measure.position == in.position);
    uint8_t copy[HANDSHAKE_BYTES] = {0};
    packet_stream_t out = packet_writer(copy, sizeof(copy));
    CHECK(handshake_message(&out, &message) == HANDSHAKE_OK && out.position == in.position);
    CHECK(memcmp(bytes, copy, sizeof(copy)) == 0);
    return message;
}

static void handshake_test_codec(void)
{
    const uint8_t golden[HANDSHAKE_BYTES] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0xC1, 3, 15, 16, 0, 0, 0, 0,
        21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36
    };
    handshake_message_t message = handshake_test_decode(golden, HANDSHAKE_RESPONSE);
    CHECK(message.identity.protocol == GAME.protocol && message.identity.version == GAME.version);
    CHECK(message.nonce == NONCE && message.issued_ms == UINT64_C(0x1C1B1A1918171615));
    CHECK(message.cookie == UINT64_C(0x24232221201F1E1D));
    uint8_t buf[HANDSHAKE_BYTES + 1] = {0};
    for (size_t n = 0; n < HANDSHAKE_BYTES; n++) {
        packet_stream_t out = packet_writer(buf, n);
        buf[n] = 1;
        CHECK(handshake_message(&out, &message) == HANDSHAKE_ERR_SPACE && buf[n] == 1);
        packet_stream_t in = packet_reader(golden, n);
        handshake_message_t result = {.nonce = 1, .kind = HANDSHAKE_DISCONNECT};
        CHECK(handshake_message(&in, &result) == HANDSHAKE_ERR_FORMAT);
        CHECK(result.nonce == 1 && result.kind == HANDSHAKE_DISCONNECT);
    }
    memcpy(buf, golden, sizeof(golden));
    packet_stream_t in = packet_reader(buf, sizeof(buf));
    CHECK(handshake_message(&in, &message) == HANDSHAKE_ERR_FORMAT);
    buf[KIND_OFFSET] = UINT8_MAX;
    in = packet_reader(buf, HANDSHAKE_BYTES);
    CHECK(handshake_message(&in, &message) == HANDSHAKE_ERR_FORMAT);
    CHECK(message.kind == HANDSHAKE_RESPONSE);
    message.kind = HANDSHAKE_REQUEST;
    packet_stream_t measure = packet_measure();
    CHECK(handshake_message(&measure, &message) == HANDSHAKE_ERR_FORMAT);
    in = packet_reader(NULL, HANDSHAKE_BYTES);
    CHECK(handshake_message(&in, &message) == HANDSHAKE_ERR_ARG);
    CHECK(handshake_message(NULL, &message) == HANDSHAKE_ERR_ARG);
}

static handshake_datagram_t handshake_test_arrival(const uint8_t *data, uint64_t now)
{
    return (handshake_datagram_t){
        .peer = SOURCE, .now_ms = now, .data = data, .size = HANDSHAKE_BYTES
    };
}

static void handshake_test_request(handshake_t *client, uint8_t *bytes)
{
    uint8_t copy[HANDSHAKE_BYTES] = {0};
    handshake_connect_t connect = {.game = GAME, .peer = SOURCE};
    CHECK(handshake_init(client, connect, 0) == HANDSHAKE_ERR_ARG);
    connect.nonce = NONCE;
    CHECK(handshake_init(client, connect, 0) == HANDSHAKE_OK);
    CHECK(handshake_poll(client, bytes, 0));
    CHECK(handshake_test_decode(bytes, HANDSHAKE_REQUEST).nonce == NONCE);
    CHECK(!handshake_poll(client, copy, HANDSHAKE_RETRY_MS - 1));
    CHECK(handshake_poll(client, copy, HANDSHAKE_RETRY_MS));
    CHECK(!memcmp(bytes, copy, sizeof(copy)));
}

static void handshake_test_challenge(handshake_t *server, uint8_t *out,
                                     const handshake_server_t *config, const uint8_t *bytes)
{
    uint8_t buf[NET_DATAGRAM_BYTES] = {0};
    uint8_t reply[HANDSHAKE_BYTES] = {0};
    memcpy(buf, bytes, HANDSHAKE_BYTES);
    handshake_datagram_t input = handshake_test_arrival(buf, START);
    CHECK(handshake_receive(NULL, reply, config, input) == HANDSHAKE_ERR_ARG);
    CHECK(handshake_receive(server, reply, NULL, input) == HANDSHAKE_ERR_ARG);
    handshake_server_t other = *config;
    other.game.version ^= 1;
    CHECK(handshake_receive(server, reply, &other, input) == HANDSHAKE_IGNORED);
    input.peer = OTHER;
    for (size_t n = 0; n <= sizeof(buf); n++) {
        input.size = n;
        handshake_status_t status = handshake_receive(server, reply, config, input);
        CHECK(status == (n == sizeof(reply) ? HANDSHAKE_REPLY : HANDSHAKE_ERR_FORMAT));
    }
    uint32_t seed = 1;
    input.size = sizeof(reply);
    for (size_t i = 0; i < DATA_RUNS; i++) {
        for (size_t j = 0; j < sizeof(reply); j++)
            buf[j] = (uint8_t)(packet_test_draw(&seed) >> TEST_HIGH_SHIFT);
        CHECK(handshake_receive(server, reply, config, input) != HANDSHAKE_REPLY);
    }
    input = handshake_test_arrival(bytes, START);
    CHECK(handshake_receive(server, out, config, input) == HANDSHAKE_REPLY);
    CHECK(handshake_test_decode(out, HANDSHAKE_CHALLENGE).issued_ms == START);
    CHECK(memcmp(out, reply, sizeof(reply)) != 0);
}

static void handshake_test_tamper(handshake_t *server, const handshake_server_t *config,
                                  const uint8_t *response)
{
    uint8_t buf[HANDSHAKE_BYTES] = {0};
    uint8_t reply[HANDSHAKE_BYTES] = {0};
    handshake_datagram_t input = handshake_test_arrival(buf, START);
    for (size_t bit = 0; bit < sizeof(buf) * PACKET_BYTE_BITS; bit++) {
        memcpy(buf, response, sizeof(buf));
        buf[bit / PACKET_BYTE_BITS] ^= (uint8_t)(1u << (bit % PACKET_BYTE_BITS));
        CHECK(handshake_receive(server, reply, config, input) != HANDSHAKE_REPLY);
    }
    input = handshake_test_arrival(response, START);
    input.peer = OTHER;
    CHECK(handshake_receive(server, reply, config, input) == HANDSHAKE_ERR_COOKIE);
    input = handshake_test_arrival(response, START - 1);
    CHECK(handshake_receive(server, reply, config, input) == HANDSHAKE_IGNORED);
    input.now_ms = START + HANDSHAKE_TIMEOUT_MS;
    CHECK(handshake_receive(server, reply, config, input) == HANDSHAKE_IGNORED);
}

static void handshake_test_confirm(handshake_t *client, handshake_t *server, uint8_t *reply,
                                   const uint8_t *response)
{
    uint8_t buf[HANDSHAKE_BYTES] = {0};
    CHECK(server->phase == HANDSHAKE_OPEN && server->identity.salt != 0);
    CHECK(handshake_test_decode(reply, HANDSHAKE_CONNECTED).cookie == server->cookie);
    reply[SALT_OFFSET] ^= 1;
    handshake_datagram_t input = handshake_test_arrival(reply, 250);
    CHECK(handshake_receive(client, buf, NULL, input) == HANDSHAKE_ERR_FORMAT);
    CHECK(client->phase == HANDSHAKE_RESPONDING);
    CHECK(handshake_poll(client, buf, 200 + HANDSHAKE_RETRY_MS));
    CHECK(!memcmp(buf, response, sizeof(buf)));
    input = handshake_test_arrival(buf, START + HANDSHAKE_RETRY_MS);
    CHECK(handshake_receive(server, reply, NULL, input) == HANDSHAKE_REPLY);
    CHECK(server->heard_ms == START);
    input = handshake_test_arrival(reply, 400);
    CHECK(handshake_receive(client, buf, NULL, input) == HANDSHAKE_OK);
    CHECK(client->phase == HANDSHAKE_OPEN && client->identity.salt == server->identity.salt);
    CHECK(handshake_receive(client, buf, NULL, input) == HANDSHAKE_IGNORED);
}

static void handshake_test_establish(handshake_t *client, handshake_t *server)
{
    uint64_t key = UINT64_C(0x5588AABBCCDD0011);
    handshake_server_t config = {
        .game = GAME, .cookie = handshake_test_cookie, .context = &key
    };
    uint8_t bytes[HANDSHAKE_BYTES] = {0};
    uint8_t offer[HANDSHAKE_BYTES] = {0};
    uint8_t response[HANDSHAKE_BYTES] = {0};
    uint8_t reply[HANDSHAKE_BYTES] = {0};
    handshake_test_request(client, bytes);
    *server = (handshake_t){0};
    uint8_t before[sizeof(*server)] = {0};
    memcpy(before, server, sizeof(before));
    handshake_test_challenge(server, offer, &config, bytes);
    CHECK(!memcmp(before, server, sizeof(before)));
    handshake_datagram_t input = handshake_test_arrival(offer, 200);
    input.peer = OTHER;
    CHECK(handshake_receive(client, reply, NULL, input) == HANDSHAKE_IGNORED);
    input.peer = SOURCE;
    CHECK(handshake_receive(client, response, NULL, input) == HANDSHAKE_REPLY);
    input.now_ms++;
    CHECK(handshake_receive(client, reply, NULL, input) == HANDSHAKE_IGNORED);
    CHECK(handshake_test_decode(response, HANDSHAKE_RESPONSE).nonce == NONCE);
    handshake_test_tamper(server, &config, response);
    uint64_t saved = key;
    key = 0;
    input = handshake_test_arrival(bytes, START);
    CHECK(handshake_receive(server, reply, &config, input) == HANDSHAKE_ERR_COOKIE);
    key = saved;
    CHECK(!memcmp(before, server, sizeof(before)));
    input = handshake_test_arrival(response, START);
    CHECK(handshake_receive(server, reply, &config, input) == HANDSHAKE_REPLY);
    handshake_test_confirm(client, server, reply, response);
}

static void handshake_test_lifetime(void)
{
    handshake_t client = {0};
    handshake_t server = {0};
    handshake_test_establish(&client, &server);
    uint8_t out[HANDSHAKE_BYTES] = {0};
    uint8_t buf[HANDSHAKE_BYTES] = {0};
    CHECK(!handshake_poll(&server, buf, server.sent_ms + HANDSHAKE_KEEPALIVE_MS - 1));
    CHECK(handshake_poll(&server, buf, server.sent_ms + HANDSHAKE_KEEPALIVE_MS));
    CHECK(handshake_test_decode(buf, HANDSHAKE_KEEPALIVE).identity.salt == client.identity.salt);
    buf[SALT_OFFSET] ^= 1;
    handshake_datagram_t input = handshake_test_arrival(buf, 900);
    CHECK(handshake_receive(&client, out, NULL, input) == HANDSHAKE_IGNORED);
    CHECK(client.heard_ms == 400);
    buf[SALT_OFFSET] ^= 1;
    input = handshake_test_arrival(buf, 901);
    CHECK(handshake_receive(&client, out, NULL, input) == HANDSHAKE_OK);
    CHECK(client.heard_ms == 901);

    packet_message_t message = {.size = HANDSHAKE_BYTES - PACKET_HEADER_BYTES};
    packet_ack_t ack = {0};
    packet_stream_t wire = packet_writer(buf, sizeof(buf));
    CHECK(packet_frame(&wire, &message, &ack, server.identity) == PACKET_OK);
    input = handshake_test_arrival(buf, 950);
    CHECK(handshake_receive(&client, out, NULL, input) == HANDSHAKE_ERR_FORMAT);
    CHECK(client.heard_ms == 901);
    packet_identity_t wrong = client.identity;
    wrong.salt ^= 1;
    wire = packet_reader(buf, sizeof(buf));
    CHECK(packet_frame(&wire, &message, &ack, wrong) == PACKET_ERR_IDENTITY);
    CHECK(!handshake_activity(&client, SOURCE, wrong, 1000));
    CHECK(!handshake_activity(&client, OTHER, client.identity, 1000));
    wire = packet_reader(buf, sizeof(buf));
    CHECK(packet_frame(&wire, &message, &ack, client.identity) == PACKET_OK);
    CHECK(handshake_activity(&client, SOURCE, client.identity, 1000));
    CHECK(!handshake_activity(&client, SOURCE, client.identity, 1000 + HANDSHAKE_TIMEOUT_MS));
    CHECK(client.phase == HANDSHAKE_TIMED_OUT);
    CHECK(!handshake_poll(&server, out, server.heard_ms + HANDSHAKE_TIMEOUT_MS));
    CHECK(server.phase == HANDSHAKE_TIMED_OUT);
}

static void handshake_test_clock_edge(void)
{
    handshake_t client = {0};
    uint8_t out[HANDSHAKE_BYTES] = {0};
    uint64_t edge = UINT64_MAX - HANDSHAKE_TIMEOUT_MS;
    handshake_connect_t connect = {.game = GAME, .peer = SOURCE, .nonce = NONCE};
    CHECK(handshake_init(&client, connect, edge) == HANDSHAKE_OK);
    CHECK(handshake_poll(&client, out, edge));
    CHECK(!handshake_poll(&client, out, edge - 1));
    CHECK(!handshake_poll(&client, out, UINT64_MAX));
    CHECK(client.phase == HANDSHAKE_TIMED_OUT);
}

static void handshake_test_close(void)
{
    handshake_t client = {0};
    handshake_t server = {0};
    handshake_test_establish(&client, &server);
    uint8_t buf[HANDSHAKE_BYTES] = {0};
    uint8_t reply[HANDSHAKE_BYTES] = {0};
    uint64_t now = 500;
    for (uint32_t i = 0; i < HANDSHAKE_NOTICES; i++) {
        handshake_disconnect(&client);
        CHECK(handshake_poll(&client, buf, now));
        CHECK(!handshake_poll(&client, reply, now));
        handshake_message_t notice = handshake_test_decode(buf, HANDSHAKE_DISCONNECT);
        CHECK(notice.identity.salt == server.identity.salt);
        now += HANDSHAKE_RETRY_MS;
    }
    CHECK(client.phase == HANDSHAKE_CLOSED && !handshake_poll(&client, buf, now));
    now = server.sent_ms + HANDSHAKE_KEEPALIVE_MS;
    buf[SALT_OFFSET] ^= 1;
    handshake_datagram_t input = handshake_test_arrival(buf, now);
    CHECK(handshake_receive(&server, reply, NULL, input) == HANDSHAKE_IGNORED);
    CHECK(server.phase == HANDSHAKE_OPEN);
    buf[SALT_OFFSET] ^= 1;
    CHECK(handshake_receive(&server, reply, NULL, input) == HANDSHAKE_OK);
    CHECK(server.phase == HANDSHAKE_CLOSED);
    CHECK(handshake_receive(&server, reply, NULL, input) == HANDSHAKE_IGNORED);
    CHECK(!handshake_poll(&server, reply, now));
}

static void handshake_test_tick(handshake_t *session, packet_test_endpoint_t end,
                                const handshake_server_t *config, uint64_t now)
{
    uint8_t out[HANDSHAKE_BYTES] = {0};
    net_event_t event = {0};
    while (packet_test_poll(end.net, &event)) {
        handshake_datagram_t input = {
            .peer = event.peer, .now_ms = now, .data = event.bytes, .size = event.size
        };
        handshake_status_t status = handshake_receive(session, out, config, input);
        CHECK(status == HANDSHAKE_OK || status == HANDSHAKE_REPLY || status == HANDSHAKE_IGNORED);
        if (status == HANDSHAKE_REPLY) {
            CHECK(sizeof(out) <= event.size);
            CHECK(net_send(end.net, event.peer, out, sizeof(out)) == NET_OK);
        }
    }
    if (handshake_poll(session, out, now))
        CHECK(net_send(end.net, end.peer, out, sizeof(out)) == NET_OK);
    if (now >= HANDSHAKE_TIMEOUT_MS)
        CHECK(session->phase == HANDSHAKE_OPEN && session->heard_ms > now - HANDSHAKE_TIMEOUT_MS);
}

static void handshake_test_loop(uint32_t seed, uint32_t loss)
{
    net_loop_config_t link = {
        .seed = seed, .loss = loss, .delay_ms = DELAY_MS, .jitter_ms = JITTER_MS,
        .duplicate = DUPLICATE, .reorder = REORDER, .reorder_ms = REORDER_MS
    };
    packet_test_endpoint_t ends[TEST_SIDES] = {0};
    packet_test_open(ends, &link);
    uint64_t key = UINT64_MAX;
    handshake_t client = {0};
    handshake_t server = {0};
    handshake_server_t config = {
        .game = GAME, .cookie = handshake_test_cookie, .context = &key
    };
    handshake_connect_t connect = {.game = GAME, .peer = ends[TEST_CLIENT].peer, .nonce = NONCE};
    CHECK(handshake_init(&client, connect, 0) == HANDSHAKE_OK);
    const uint64_t limit = TIMEOUT_PERIODS * HANDSHAKE_TIMEOUT_MS;
    for (uint64_t now = 0; now <= limit; now += STEP_MS) {
        handshake_test_tick(&client, ends[TEST_CLIENT], NULL, now);
        handshake_test_tick(&server, ends[TEST_SERVER], &config, now);
        CHECK(net_loop_advance(ends[TEST_CLIENT].net, STEP_MS) == NET_OK);
    }
    CHECK(client.identity.salt == server.identity.salt);
    net_destroy(ends[TEST_CLIENT].net);
    net_destroy(ends[TEST_SERVER].net);
}
