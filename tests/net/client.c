/* client.c: client sessions against the real server over a deterministic loopback link. */

#include <string.h>

#include "nn3d/client.h"
#include "packet_test.h"

enum {
    STEP_MS = 10,
    STEPS_PER_S = 100,
    PROTOCOL = 245,
    BUDGET = 32768,
    RETRY_MS = 120,
    TRANSFER_MS = 4000,
    SMALL = 40,
    LARGE = 20000, /* 80 pieces, more than two reliable windows. */
    MESSAGES = 6,
    DATAGRAMS = 400,
    SEEDS = 12,
    LIMIT = 3000
};
static const float STEP_S = 0.01f;
static const packet_identity_t GAME = {.protocol = PROTOCOL, .version = 1};

/* One client, one host-side reliable route and the server that admits them. */
typedef struct {
    net_t *ends[TEST_SIDES];
    server_t server;
    client_t client;
    server_client_t joined;
    delivery_t host;
    uint8_t client_storage[LARGE];
    uint8_t host_storage[LARGE];
    uint8_t seen[DATAGRAMS];
    uint64_t now_ms;
    size_t joins;
    size_t leaves;
    size_t client_next;
    size_t host_next;
    size_t datagrams;
    bool admitted;
    bool timed_out;
    bool skip_control;
    bool skip_client_control;
} rig_t;

/* The full windows and message buffers stay off the WebAssembly stack. */
static rig_t rig;
static uint8_t messages[MESSAGES][LARGE];

/* Deterministic test fixture only. */
static uint64_t rig_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued);
/* Track admission and record each unreliable datagram once. */
static void rig_event(void *context, const server_event_t *event);
/* Start a server that outlives individual connections. */
static void rig_open(void);
/* Open a fresh link and client attempt against the running server. */
static void rig_connect(const net_loop_config_t *link, uint64_t nonce);
/* Release both ends of the current link. */
static void rig_close(void);
/* Client settings that individual tests adjust. */
static client_cfg_t rig_config(uint64_t nonce);
/* Advance the clock and both ends by one step, delivering every ready datagram. */
static client_status_t rig_step(void);
/* Drain and answer on the server side. */
static void rig_serve(void);
/* Step until the session opens and the server has admitted it. */
static void rig_join(void);
/* The size of one test message. The third is larger than the reliable window. */
static size_t message_size(size_t index);
/* Compare one completed message with the original and count it. */
static void message_check(delivery_payload_t message, size_t *next);
/* Queue and take as many messages as one step allows on both ends. */
static void exchange_reliable(size_t *client_sent, size_t *host_sent);
/* Feed a copy of one event and require that the client ignores it. */
static void hostile_refuse(net_event_t event);
/* Damage each part of a valid datagram that identifies its peer, route and session. */
static void hostile_damage(net_event_t event);
/* Exchange messages and datagrams both ways under one seed. */
static void test_exchange(uint32_t seed);
/* A silent server ends both a pending and an open session. */
static void test_timeout(void);
/* Either game or reliable traffic alone keeps an open client alive. */
static void test_refresh(uint8_t route);
/* A new attempt starts with empty receipt history and fresh traffic counters. */
static void test_stats(void);
/* Rejoin the same server and check the first datagrams and repeated receipts. */
static void test_sparse(void);
/* Samples advance across sequence wrap but not on late receipts. */
static void test_wrap(void);
/* A dropped link reports LOST, and a fresh client joins the same server. */
static void test_reconnect(void);
/* Capture a real first piece for replay against a different session. */
static net_event_t rig_piece(size_t index, size_t size);
/* Only the fresh session can spend the server's receive budget or complete a message. */
static void test_server_route(void);
/* Repeats consume the budget and an incomplete transfer still reports a fault. */
static void test_server_limits(void);
/* Notices close the server's side. An unopened session closes at once. */
static void test_disconnect(void);
/* Stalled and oversized transfers end the session with a recorded fault. */
static void test_faults(void);
/* No rolling second exceeds the budget, and retries still finish the transfer. */
static void test_budget(void);
/* The smallest budget still delivers reliable messages both ways beside constant game data. */
static void test_minimum(bool upload, bool download);
/* Send one game datagram and check the rolling second. Counts the sends that went out. */
static size_t minimum_send(uint64_t totals[LIMIT], size_t step);
/* Foreign, malformed, early and repeated datagrams change nothing. */
static void test_hostile(void);
/* Invalid settings, payloads and clocks are refused. */
static void test_arguments(void);
/* Route-level errors that a client session cannot reach. */
static void test_delivery(void);
/* A valid frame can carry a piece too short for a fragment header. */
static void test_short_piece(void);

int main(void)
{
    for (size_t i = 0; i < MESSAGES; i++) {
        for (size_t j = 0; j < LARGE; j++)
            messages[i][j] = (uint8_t)(i * 31 + j * 7 + j / 251);
    }
    test_arguments();
    test_delivery();
    test_short_piece();
    for (uint32_t seed = 1; seed <= SEEDS; seed++)
        test_exchange(seed);
    puts("PASS reliable and unreliable exchange under loss, duplication and reordering");
    test_timeout();
    test_refresh(SERVER_DATA);
    test_refresh(CLIENT_RELIABLE);
    test_stats();
    test_wrap();
    test_reconnect();
    test_server_route();
    test_server_limits();
    test_disconnect();
    test_faults();
    test_budget();
    test_minimum(true, true);
    test_minimum(true, false);
    test_minimum(false, true);
    puts("PASS the smallest budget carries reliable traffic beside game data");
    test_hostile();
    return EXIT_SUCCESS;
}

static uint64_t rig_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued)
{
    (void)context;
    return peer.id * 7919 + nonce * 31 + issued + 1;
}

static void rig_event(void *context, const server_event_t *event)
{
    rig_t *r = context;
    if (event->kind == SERVER_JOIN) {
        delivery_cfg_t cfg = {
            .storage = r->host_storage, .capacity = sizeof(r->host_storage),
            .transfer_ms = TRANSFER_MS, .retry_ms = RETRY_MS, .route = CLIENT_RELIABLE
        };
        CHECK(server_attach_delivery(&r->server, event->client.ref, &r->host, cfg) == SERVER_OK);
        r->joined = event->client;
        r->admitted = true;
        r->joins++;
    }
    if (event->kind == SERVER_LEAVE) {
        r->admitted = false;
        r->timed_out = event->timed_out;
        r->leaves++;
    }
    if (event->kind == SERVER_MESSAGE) {
        size_t index = event->bytes[0] | ((size_t)event->bytes[1] << PACKET_BYTE_BITS);
        CHECK(event->size == 2 && index < DATAGRAMS && !r->seen[index]);
        r->seen[index] = 1;
    }
}

static void rig_open(void)
{
    static const server_hooks_t hooks = {.event = rig_event};
    memset(&rig, 0, sizeof(rig));
    server_cfg_t cfg = {
        .timestep = {.step_s = STEP_S, .max_steps = 1, .max_frame_s = STEP_S},
        .hooks = &hooks, .context = &rig, .capacity = 2,
        .messages_per_client = NET_LOOP_PACKETS, .messages_per_tick = 2 * NET_LOOP_PACKETS,
        .admission = {.game = GAME, .cookie = rig_cookie}
    };
    CHECK(server_init(&rig.server, cfg) == SERVER_OK);
}

static client_cfg_t rig_config(uint64_t nonce)
{
    return (client_cfg_t){
        .net = rig.ends[TEST_CLIENT], .game = GAME, .nonce = nonce,
        .storage = rig.client_storage, .capacity = sizeof(rig.client_storage),
        .transfer_ms = TRANSFER_MS, .retry_ms = RETRY_MS, .bytes_per_s = BUDGET
    };
}

static void rig_connect(const net_loop_config_t *link, uint64_t nonce)
{
    CHECK(net_loop_create(rig.ends, link) == NET_OK);
    client_cfg_t cfg = rig_config(nonce);
    CHECK(client_init(&rig.client, &cfg) == CLIENT_OK);
    CHECK(client_phase(&rig.client) == CLIENT_WAITING);
}

static void rig_close(void)
{
    for (size_t i = 0; i < TEST_SIDES; i++) {
        net_destroy(rig.ends[i]);
        rig.ends[i] = NULL;
    }
}

static client_status_t rig_step(void)
{
    rig.now_ms += STEP_MS;
    CHECK(net_loop_advance(rig.ends[TEST_CLIENT], STEP_MS) == NET_OK);
    client_status_t status = client_advance(&rig.client, rig.now_ms);
    net_event_t event = {0};
    packet_message_t message = {0};
    while (net_poll(rig.ends[TEST_CLIENT], &event) == NET_OK) {
        if (rig.skip_control && event.size && event.bytes[0] == PACKET_CONTROL)
            continue;
        client_status_t received = client_receive(&rig.client, &message, &event);
        CHECK(received >= CLIENT_OK);
        CHECK(received == CLIENT_OK || !message.size);
        rig.datagrams += message.size != 0;
    }
    rig_serve();
    CHECK(server_advance(&rig.server, STEP_S) == SERVER_OK);
    return status;
}

static void rig_serve(void)
{
    net_event_t event = {0};
    while (net_poll(rig.ends[TEST_SERVER], &event) == NET_OK) {
        if (rig.skip_client_control && event.size && event.bytes[0] == PACKET_CONTROL)
            continue;
        server_source_t source = {.endpoint = rig.ends[TEST_SERVER]};
        server_status_t status = server_receive(&rig.server, source, &event);
        /* Repeated notices reach a server that has already forgotten the client. */
        CHECK(status == SERVER_OK || status == SERVER_IGNORED ||
              (status == SERVER_ERR_PEER && !rig.admitted && rig.leaves));
    }
}

static void rig_join(void)
{
    for (size_t i = 0; i < LIMIT; i++) {
        CHECK(rig_step() == CLIENT_OK);
        if (rig.admitted && client_phase(&rig.client) == CLIENT_OPEN)
            return;
    }
    CHECK(false); /* The session never opened. */
}

static size_t message_size(size_t index)
{
    static const size_t sizes[MESSAGES] = {
        SMALL, FRAGMENT_PAYLOAD, LARGE, 1, FRAGMENT_PAYLOAD + 1, SMALL
    };
    return sizes[index];
}

static void message_check(delivery_payload_t message, size_t *next)
{
    CHECK(*next < MESSAGES && message.size == message_size(*next));
    CHECK(memcmp(message.bytes, messages[*next], message.size) == 0);
    ++*next;
}

static void exchange_reliable(size_t *client_sent, size_t *host_sent)
{
    delivery_payload_t message = {0};
    while (*client_sent < MESSAGES) {
        message = (delivery_payload_t){messages[*client_sent], message_size(*client_sent)};
        if (client_queue(&rig.client, message) != CLIENT_OK)
            break;
        ++*client_sent;
    }
    while (rig.admitted && *host_sent < MESSAGES) {
        message = (delivery_payload_t){messages[*host_sent], message_size(*host_sent)};
        if (delivery_send(&rig.host, message) != DELIVERY_OK)
            break;
        ++*host_sent;
    }
    while (client_take(&rig.client, &message) == CLIENT_OK)
        message_check(message, &rig.client_next);
    while (rig.admitted && delivery_take(&rig.host, &message, rig.now_ms) == DELIVERY_OK)
        message_check(message, &rig.host_next);
}

static void test_exchange(uint32_t seed)
{
    net_loop_config_t link = packet_test_config(seed, TEST_LOSS_20, true);
    rig_open();
    rig_connect(&link, seed);
    size_t client_sent = 0;
    size_t host_sent = 0;
    size_t sent = 0;
    for (size_t i = 0; i < LIMIT; i++) {
        CHECK(rig_step() == CLIENT_OK);
        exchange_reliable(&client_sent, &host_sent);
        uint8_t bytes[2] = {(uint8_t)sent, (uint8_t)(sent >> PACKET_BYTE_BITS)};
        delivery_payload_t payload = {bytes, sizeof(bytes)};
        if (client_phase(&rig.client) != CLIENT_OPEN || sent == DATAGRAMS || i % 2)
            continue;
        if (client_send(&rig.client, payload) == CLIENT_OK)
            sent++;
        if (rig.admitted)
            (void)server_send(&rig.server, rig.joined.ref, (server_payload_t){bytes, 2});
    }
    size_t arrived = 0;
    for (size_t i = 0; i < DATAGRAMS; i++)
        arrived += rig.seen[i];
    CHECK(rig.client_next == MESSAGES && rig.host_next == MESSAGES && rig.joins == 1);
    CHECK(delivery_is_idle(&rig.client.delivery) && delivery_is_idle(&rig.host));
    CHECK(sent == DATAGRAMS && arrived > DATAGRAMS / 2 && arrived < DATAGRAMS);
    CHECK(rig.datagrams > DATAGRAMS / 2 && rig.datagrams < DATAGRAMS);
    client_stats_t stats = client_stats(&rig.client);
    CHECK(stats.loss > 0.1 && stats.loss < 0.35 && stats.rtt_ms >= 2 * TEST_DELAY_MS);
    rig_close();
}

static void test_timeout(void)
{
    const net_loop_config_t silent = {.seed = 1, .loss = NET_RATE_SCALE};
    rig_open();
    rig_connect(&silent, 1);
    size_t steps = 0;
    while (rig_step() == CLIENT_OK)
        steps++;
    /* The first step opens the transport, so the wait starts there. */
    CHECK(steps == HANDSHAKE_TIMEOUT_MS / STEP_MS);
    CHECK(client_phase(&rig.client) == CLIENT_TIMED_OUT && rig.joins == 0);
    rig_close();

    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 2);
    rig_join();
    for (size_t i = 0; i < 2 * HANDSHAKE_TIMEOUT_MS / STEP_MS; i++)
        CHECK(rig_step() == CLIENT_OK); /* Keepalives alone hold an idle session open. */
    CHECK(client_advance(&rig.client, rig.now_ms + HANDSHAKE_TIMEOUT_MS) == CLIENT_ENDED);
    CHECK(client_phase(&rig.client) == CLIENT_TIMED_OUT);
    uint8_t byte = 1;
    CHECK(client_send(&rig.client, (delivery_payload_t){&byte, 1}) == CLIENT_ERR_STATE);
    CHECK(client_queue(&rig.client, (delivery_payload_t){&byte, 1}) == CLIENT_ERR_STATE);
    rig_close();
    puts("PASS pending and open sessions time out, idle sessions stay alive");
}

static void test_refresh(uint8_t route)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    rig_join();
    rig.skip_control = true;
    /* Only reliable acknowledgements may refresh the server in the second case. */
    rig.skip_client_control = route == CLIENT_RELIABLE;
    size_t received = 0;
    for (size_t i = 0; i < 2 * HANDSHAKE_TIMEOUT_MS / STEP_MS; i++) {
        if (i % STEPS_PER_S == 0) {
            if (route == SERVER_DATA) {
                server_payload_t data = {messages[0], SMALL};
                CHECK(server_send(&rig.server, rig.joined.ref, data) == SERVER_OK);
            } else {
                delivery_payload_t data = {messages[0], SMALL};
                CHECK(delivery_send(&rig.host, data) == DELIVERY_OK);
            }
        }
        CHECK(rig_step() == CLIENT_OK && client_phase(&rig.client) == CLIENT_OPEN);
        delivery_payload_t message = {0};
        if (client_take(&rig.client, &message) == CLIENT_OK)
            received++;
    }
    CHECK(route == SERVER_DATA ? rig.datagrams > 1 : received > 1);
    CHECK(rig.admitted && !rig.leaves);
    rig_close();
}

static void test_stats(void)
{
    const net_loop_config_t lossy = packet_test_config(TEST_SEED, TEST_LOSS_20, false);
    rig_open();
    rig_connect(&lossy, 1);
    rig_join();
    for (size_t i = 0; i < 100; i++) {
        uint8_t bytes[2] = {(uint8_t)i, 0};
        CHECK(client_send(&rig.client, (delivery_payload_t){bytes, 2}) == CLIENT_OK);
        CHECK(server_send(&rig.server, rig.joined.ref, (server_payload_t){bytes, 2}) == SERVER_OK);
        CHECK(rig_step() == CLIENT_OK);
    }
    client_stats_t stats = client_stats(&rig.client);
    CHECK(stats.loss > 0 && stats.rtt_ms && stats.sent_bytes && stats.received_bytes);
    CHECK(rig.datagrams > PACKET_WINDOW);
    CHECK(net_disconnect(rig.ends[TEST_CLIENT], rig.client.session.peer) == NET_OK);
    CHECK(rig_step() == CLIENT_OK && client_phase(&rig.client) == CLIENT_LOST);
    rig_close();
    test_sparse();
    puts("PASS reconnect resets traffic and receipts, repeated feedback keeps the round trip");
}

static void test_sparse(void)
{
    enum { DELAY_MS = 40, REPLY_MS = 50, SAMPLE_MS = REPLY_MS + DELAY_MS };
    const net_loop_config_t clean = {.seed = 1, .delay_ms = DELAY_MS};
    rig_connect(&clean, 2);
    client_stats_t stats = client_stats(&rig.client);
    CHECK(stats.loss == 0 && !stats.rtt_ms && !stats.sent_bytes && !stats.received_bytes);
    rig_join();
    memset(rig.seen, 0, sizeof(rig.seen));
    rig.datagrams = 0;
    for (size_t i = 0; i < 2 * STEPS_PER_S; i++) {
        if (i % STEPS_PER_S == 0) {
            uint8_t bytes[2] = {(uint8_t)(i / STEPS_PER_S), 0};
            CHECK(client_send(&rig.client, (delivery_payload_t){bytes, 2}) == CLIENT_OK);
        }
        CHECK(rig_step() == CLIENT_OK);
        size_t ms = (i + 1) * STEP_MS;
        if (ms % REPLY_MS == 0) {
            server_payload_t data = {messages[0], SMALL};
            CHECK(server_send(&rig.server, rig.joined.ref, data) == SERVER_OK);
        }
        if (ms >= SAMPLE_MS) {
            CHECK(client_stats(&rig.client).rtt_ms == SAMPLE_MS);
            CHECK(rig.datagrams == (ms - DELAY_MS) / REPLY_MS);
        }
    }
    rig_close();
}

static void test_wrap(void)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    rig_join();
    /* Start one send before the sequence wraps, with no outstanding receipts. */
    rig.client.next = UINT16_MAX;
    rig.client.loss.first = UINT16_MAX;
    net_event_t late = {0};
    packet_message_t message = {0};
    for (size_t i = 0; i < 2; i++) {
        uint8_t bytes[2] = {(uint8_t)i, 0};
        CHECK(client_send(&rig.client, (delivery_payload_t){bytes, 2}) == CLIENT_OK);
        for (size_t j = 0; j <= i; j++)
            CHECK(rig_step() == CLIENT_OK);
        CHECK(server_send(&rig.server, rig.joined.ref, (server_payload_t){bytes, 2}) == SERVER_OK);
        net_event_t event = {0};
        CHECK(net_poll(rig.ends[TEST_CLIENT], &event) == NET_OK && event.bytes[0] == SERVER_DATA);
        if (!i) {
            /* Hold a second datagram with this receipt until the newer one arrives. */
            server_payload_t data = {bytes, 2};
            CHECK(server_send(&rig.server, rig.joined.ref, data) == SERVER_OK);
            CHECK(net_poll(rig.ends[TEST_CLIENT], &late) == NET_OK);
        }
        CHECK(client_receive(&rig.client, &message, &event) == CLIENT_OK);
        CHECK(client_stats(&rig.client).rtt_ms == (i + 1) * STEP_MS);
    }
    CHECK(client_receive(&rig.client, &message, &late) == CLIENT_OK && message.size == 2);
    CHECK(client_stats(&rig.client).rtt_ms == 2 * STEP_MS);
    rig_close();
}

static void test_reconnect(void)
{
    net_loop_config_t link = packet_test_config(TEST_SEED, TEST_LOSS_20, true);
    rig_open();
    size_t client_sent = 0;
    size_t host_sent = 0;
    for (uint64_t attempt = 1; attempt <= 3; attempt++) {
        rig_connect(&link, attempt);
        rig_join();
        CHECK(rig.joins == attempt && rig.leaves == attempt - 1);
        exchange_reliable(&client_sent, &host_sent);
        for (size_t i = 0; i < 5; i++)
            CHECK(rig_step() == CLIENT_OK);
        if (attempt == 3)
            break;
        /* Drop the link in the middle of the large transfer, then start clean. */
        CHECK(!delivery_is_idle(&rig.client.delivery));
        CHECK(net_disconnect(rig.ends[TEST_CLIENT], rig.client.session.peer) == NET_OK);
        CHECK(rig_step() >= CLIENT_OK || rig.client.lost);
        CHECK(client_phase(&rig.client) == CLIENT_LOST && rig.leaves == attempt);
        CHECK(client_advance(&rig.client, rig.now_ms) == CLIENT_ENDED);
        rig_close();
        client_sent = host_sent = rig.client_next = rig.host_next = 0;
    }
    for (size_t i = 0; i < LIMIT; i++) {
        CHECK(rig_step() == CLIENT_OK);
        exchange_reliable(&client_sent, &host_sent);
    }
    CHECK(rig.client_next == MESSAGES && rig.host_next == MESSAGES);
    rig_close();
    puts("PASS a fresh client rejoins and restarts its transfers");
}

static net_event_t rig_piece(size_t index, size_t size)
{
    delivery_payload_t payload = {messages[index], size};
    CHECK(client_queue(&rig.client, payload) == CLIENT_OK);
    CHECK(client_advance(&rig.client, rig.now_ms) == CLIENT_OK);
    net_event_t event = {0};
    CHECK(net_poll(rig.ends[TEST_SERVER], &event) == NET_OK);
    CHECK(event.kind == NET_DATAGRAM && event.size && event.bytes[0] == CLIENT_RELIABLE);
    return event;
}

static void test_server_route(void)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    rig_join();
    nn_ref_t old = rig.joined.ref;
    net_event_t late = rig_piece(0, SMALL);
    CHECK(net_disconnect(rig.ends[TEST_CLIENT], rig.client.session.peer) == NET_OK);
    CHECK(rig_step() == CLIENT_OK && rig.leaves == 1);
    rig_close();
    rig_connect(&clean, 2);
    rig_join();
    server_source_t source = rig.joined.source;
    CHECK(rig.joined.ref.slot == old.slot && rig.joined.ref.generation != old.generation);
    CHECK(server_attach_delivery(&rig.server, old, &rig.host, (delivery_cfg_t){0}) ==
          SERVER_ERR_PEER);
    late.peer = rig.joined.peer;
    CHECK(server_receive(&rig.server, source, &late) == SERVER_IGNORED);
    net_event_t fresh = rig_piece(1, SMALL);
    net_event_t other = fresh;
    other.peer.id++;
    CHECK(server_receive(&rig.server, source, &other) == SERVER_IGNORED);
    other = fresh;
    other.size = PACKET_ROUTE_BYTES;
    CHECK(server_receive(&rig.server, source, &other) == SERVER_IGNORED);
    CHECK(!rig.host.reply && rig.server.messages == 0);
    CHECK(server_receive(&rig.server, source, &fresh) == SERVER_OK);
    CHECK(rig.server.messages == 1 && rig.admitted && rig.joins == 2);
    delivery_payload_t message = {0};
    CHECK(delivery_take(&rig.host, &message, rig.now_ms) == DELIVERY_OK);
    CHECK(message.size == SMALL && !memcmp(message.bytes, messages[1], SMALL));
    CHECK(delivery_take(&rig.host, &message, rig.now_ms) == DELIVERY_EMPTY);
    rig_close();
    puts("PASS reliable server ignores stale, foreign and truncated frames after reconnect");
}

static void test_server_limits(void)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    rig_join();
    server_source_t source = rig.joined.source;
    net_event_t piece = rig_piece(0, LARGE);
    for (size_t i = 0; i < rig.server.cfg.messages_per_client; i++)
        CHECK(server_receive(&rig.server, source, &piece) == SERVER_OK);
    CHECK(server_receive(&rig.server, source, &piece) == SERVER_LIMIT);
    delivery_payload_t message = {0};
    CHECK(delivery_take(&rig.host, &message, rig.now_ms) == DELIVERY_EMPTY);
    for (size_t i = 0; i < LIMIT && rig.host.fault == DELIVERY_OK; i++)
        CHECK(server_advance(&rig.server, STEP_S) == SERVER_OK);
    CHECK(rig.host.fault == DELIVERY_ERR_TIMEOUT);
    CHECK(delivery_take(&rig.host, &message, rig.now_ms) == DELIVERY_ERR_TIMEOUT);
    CHECK(server_receive(&rig.server, source, &piece) == SERVER_ERR_DELIVERY);
    rig_close();
}

static void test_disconnect(void)
{
    const net_loop_config_t clean = {.seed = 1, .delay_ms = TEST_DELAY_MS};
    rig_open();
    rig_connect(&clean, 1);
    client_disconnect(&rig.client);
    CHECK(client_phase(&rig.client) == CLIENT_CLOSED);
    rig_close();

    rig_connect(&clean, 2);
    rig_join();
    client_disconnect(&rig.client);
    CHECK(client_phase(&rig.client) == CLIENT_CLOSING);
    size_t steps = 0;
    while (rig_step() == CLIENT_OK)
        steps++;
    CHECK(steps <= HANDSHAKE_NOTICES * HANDSHAKE_RETRY_MS / STEP_MS);
    for (size_t i = 0; i < 3; i++)
        CHECK(rig_step() == CLIENT_ENDED);
    CHECK(client_phase(&rig.client) == CLIENT_CLOSED && rig.leaves == 1 && !rig.timed_out);
    client_disconnect(NULL);
    rig_close();
    puts("PASS orderly and early disconnects");
}

static void test_faults(void)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    rig_join();
    /* The host starts a message and never finishes it. */
    CHECK(delivery_send(&rig.host, (delivery_payload_t){messages[0], LARGE}) == DELIVERY_OK);
    delivery_payload_t message = {0};
    CHECK(rig_step() == CLIENT_OK && rig_step() == CLIENT_OK);
    CHECK(client_take(&rig.client, &message) == CLIENT_EMPTY);
    rig.host.tx = (packet_tx_t){0};
    rig.host.queueing = false;
    while (client_phase(&rig.client) == CLIENT_OPEN)
        (void)rig_step();
    CHECK(client_phase(&rig.client) == CLIENT_FAILED);
    CHECK(rig.client.delivery.fault == DELIVERY_ERR_TIMEOUT);
    CHECK(client_take(&rig.client, &message) == CLIENT_ENDED);
    rig_close();

    rig_open();
    rig_connect(&clean, 2);
    client_cfg_t cfg = rig_config(2);
    cfg.capacity = SMALL - 1;
    CHECK(client_init(&rig.client, &cfg) == CLIENT_OK);
    rig_join();
    CHECK(delivery_send(&rig.host, (delivery_payload_t){messages[0], SMALL}) == DELIVERY_OK);
    CHECK(rig_step() == CLIENT_OK && rig_step() == CLIENT_OK);
    CHECK(client_take(&rig.client, &message) == CLIENT_ENDED);
    CHECK(rig.client.delivery.fault == DELIVERY_ERR_SPACE);
    CHECK(client_advance(&rig.client, rig.now_ms) == CLIENT_ENDED);
    rig_close();
    puts("PASS stalled and oversized transfers end the session");
}

static void test_budget(void)
{
    enum { TIGHT = 4000 };
    const net_loop_config_t clean = {.seed = 1};
    static uint64_t totals[LIMIT];
    rig_open();
    rig_connect(&clean, 1);
    client_cfg_t cfg = rig_config(1);
    cfg.bytes_per_s = TIGHT;
    CHECK(client_init(&rig.client, &cfg) == CLIENT_OK);
    CHECK(client_queue(&rig.client, (delivery_payload_t){messages[0], LARGE / 2}) == CLIENT_OK);
    size_t limited = 0;
    delivery_payload_t message = {0};
    bool complete = false;
    for (size_t i = 0; i < LIMIT; i++) {
        CHECK(rig_step() == CLIENT_OK);
        client_status_t sent = CLIENT_OK;
        if (client_phase(&rig.client) == CLIENT_OPEN && i % 10 == 0)
            sent = client_send(&rig.client, (delivery_payload_t){(const uint8_t[]){0, 0}, 2});
        rig.seen[0] = 0;
        limited += sent == CLIENT_LIMIT;
        CHECK(sent == CLIENT_OK || sent == CLIENT_LIMIT);
        totals[i] = client_stats(&rig.client).sent_bytes;
        uint64_t before = i >= STEPS_PER_S ? totals[i - STEPS_PER_S] : 0;
        CHECK(totals[i] - before <= TIGHT);
        complete |= rig.admitted &&
                    delivery_take(&rig.host, &message, rig.now_ms) == DELIVERY_OK;
    }
    CHECK(limited && complete && message.size == LARGE / 2);
    rig_close();
    puts("PASS the rolling byte budget holds and transfers still finish");
}

static size_t minimum_send(uint64_t totals[LIMIT], size_t step)
{
    static const uint8_t bytes[2] = {0};
    client_status_t sent = client_send(&rig.client, (delivery_payload_t){bytes, sizeof(bytes)});
    rig.seen[0] = 0;
    CHECK(sent == CLIENT_OK || sent == CLIENT_LIMIT || client_phase(&rig.client) != CLIENT_OPEN);
    totals[step] = client_stats(&rig.client).sent_bytes;
    uint64_t before = step >= STEPS_PER_S ? totals[step - STEPS_PER_S] : 0;
    CHECK(totals[step] - before <= CLIENT_MIN_BYTES_PER_S);
    return sent == CLIENT_OK;
}

static void test_minimum(bool upload, bool download)
{
    enum { SIZE = 2 * FRAGMENT_PAYLOAD, START = 2 * STEPS_PER_S };
    const net_loop_config_t clean = {.seed = 1};
    static uint64_t totals[LIMIT];
    rig_open();
    rig_connect(&clean, 1);
    client_cfg_t cfg = rig_config(1);
    cfg.bytes_per_s = CLIENT_MIN_BYTES_PER_S;
    CHECK(client_init(&rig.client, &cfg) == CLIENT_OK);
    const delivery_payload_t request = {messages[0], SIZE};
    const delivery_payload_t reply = {messages[1], SIZE};
    delivery_payload_t up = {0};
    delivery_payload_t down = {0};
    size_t sent = 0;
    for (size_t i = 0; i < LIMIT; i++) {
        CHECK(rig_step() == CLIENT_OK);
        if (i == START) {
            CHECK(rig.admitted && sent && sent < STEPS_PER_S);
            if (upload)
                CHECK(client_queue(&rig.client, request) == CLIENT_OK);
            if (download)
                CHECK(delivery_send(&rig.host, reply) == DELIVERY_OK);
        }
        if (!up.size && rig.admitted)
            (void)delivery_take(&rig.host, &up, rig.now_ms);
        if (!down.size)
            (void)client_take(&rig.client, &down);
        sent += minimum_send(totals, i);
    }
    CHECK(upload ? up.size == SIZE && memcmp(up.bytes, messages[0], SIZE) == 0 : !up.size);
    CHECK(download ? down.size == SIZE && memcmp(down.bytes, messages[1], SIZE) == 0 : !down.size);
    CHECK(delivery_is_idle(&rig.client.delivery) && delivery_is_idle(&rig.host) && !rig.leaves);
    rig_close();
}

static void hostile_refuse(net_event_t event)
{
    packet_message_t message = {.size = 1};
    uint64_t heard = rig.client.session.heard_ms;
    CHECK(client_receive(&rig.client, &message, &event) == CLIENT_IGNORED && !message.size);
    CHECK(rig.client.session.heard_ms == heard);
}

static void hostile_damage(net_event_t event)
{
    net_event_t bad = event;
    bad.peer.id++;
    hostile_refuse(bad);
    bad = event;
    bad.size = 0;
    hostile_refuse(bad);
    for (size_t route = CLIENT_RELIABLE; route <= UINT8_MAX; route++) {
        bad = event;
        bad.bytes[0] = (uint8_t)route;
        bad.size = route == CLIENT_RELIABLE ? PACKET_ROUTE_BYTES : bad.size;
        hostile_refuse(bad);
    }
    for (size_t i = 0; i < PACKET_HEADER_BYTES - sizeof(uint16_t); i++) {
        bad = event;
        bad.size = PACKET_ROUTE_BYTES + i;
        hostile_refuse(bad);
    }
    bad = event;
    bad.bytes[PACKET_ROUTE_BYTES] ^= 1; /* Protocol. */
    hostile_refuse(bad);
}

static void test_hostile(void)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    rig_join();
    CHECK(net_loop_advance(rig.ends[0], STEP_MS) == NET_OK);
    CHECK(server_send(&rig.server, rig.joined.ref, (server_payload_t){messages[0], 9}) ==
          SERVER_OK);
    net_event_t event = {0};
    CHECK(net_poll(rig.ends[TEST_CLIENT], &event) == NET_OK && event.bytes[0] == SERVER_DATA);
    hostile_damage(event);
    client_t early = rig.client;
    rig.client.session.phase = HANDSHAKE_RESPONDING;
    hostile_refuse(event);
    rig.client = early;
    packet_message_t message = {0};
    uint64_t before = client_stats(&rig.client).received_bytes;
    CHECK(client_receive(&rig.client, &message, &event) == CLIENT_OK && message.size == 9);
    CHECK(client_stats(&rig.client).received_bytes == before + event.size);
    CHECK(client_receive(&rig.client, &message, &event) == CLIENT_IGNORED && !message.size);
    event = (net_event_t){.kind = NET_CONNECTED, .peer = rig.client.session.peer};
    hostile_refuse(event);
    event.kind = NET_DISCONNECTED;
    event.peer.id++;
    hostile_refuse(event);
    CHECK(client_phase(&rig.client) == CLIENT_OPEN);
    rig_close();
    puts("PASS foreign, malformed, early and repeated datagrams are ignored");
}

static void test_arguments(void)
{
    const net_loop_config_t clean = {.seed = 1};
    rig_open();
    rig_connect(&clean, 1);
    client_cfg_t good = rig_config(1);
    client_cfg_t bad[] = {good, good, good, good, good, good, good};
    bad[0].net = NULL;
    bad[1].nonce = 0;
    bad[2].game.salt = 1;
    bad[3].bytes_per_s = CLIENT_MIN_BYTES_PER_S - 1;
    bad[4].retry_ms = 0;
    bad[5].transfer_ms = 0;
    bad[6].storage = NULL;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(client_init(&rig.client, &bad[i]) == CLIENT_ERR_ARG);
    CHECK(client_init(NULL, &good) == CLIENT_ERR_ARG);
    CHECK(client_init(&rig.client, NULL) == CLIENT_ERR_ARG);
    CHECK(client_advance(&(client_t){0}, 0) == CLIENT_ERR_ARG);
    CHECK(client_advance(&rig.client, 50) == CLIENT_OK);
    CHECK(client_advance(&rig.client, 49) == CLIENT_ERR_TIME);
    delivery_payload_t payload = {messages[0], 1};
    CHECK(client_send(&rig.client, payload) == CLIENT_ERR_STATE);
    payload.size = PACKET_PAYLOAD + 1;
    CHECK(client_send(&rig.client, payload) == CLIENT_ERR_ARG);
    payload.size = 0;
    CHECK(client_queue(&rig.client, payload) == CLIENT_ERR_ARG);
    CHECK(client_take(&rig.client, NULL) == CLIENT_ERR_ARG);
    CHECK(client_receive(&rig.client, NULL, &(net_event_t){0}) == CLIENT_ERR_ARG);
    CHECK(client_phase(NULL) == CLIENT_WAITING && client_stats(NULL).sent_bytes == 0);
    rig_close();
    puts("PASS invalid settings, payloads and clocks");
}

static void test_delivery(void)
{
    static delivery_t sender;
    static delivery_t receiver;
    delivery_cfg_t cfg = {.transfer_ms = 100, .retry_ms = RETRY_MS, .route = CLIENT_RELIABLE};
    CHECK(delivery_init(&receiver, cfg) == DELIVERY_OK);
    CHECK(delivery_init(&sender, cfg) == DELIVERY_OK && delivery_is_idle(&sender));
    cfg.route = PACKET_CONTROL;
    CHECK(delivery_init(&sender, cfg) == DELIVERY_ERR_ARG);
    delivery_payload_t message = {messages[0], LARGE};
    CHECK(delivery_send(&sender, message) == DELIVERY_OK && !delivery_is_idle(&sender));
    CHECK(delivery_send(&sender, message) == DELIVERY_BUSY);
    delivery_session_t session = {.identity = {.protocol = PROTOCOL, .version = 1, .salt = 3}};
    delivery_frame_t frame = {0};
    CHECK(delivery_write(&sender, &frame, session) == DELIVERY_OK);
    net_event_t event = {.kind = NET_DATAGRAM, .size = frame.size};
    memcpy(event.bytes, frame.bytes, frame.size);
    session.identity.salt++;
    CHECK(delivery_read(&receiver, &event, session) == DELIVERY_IGNORED);
    CHECK(delivery_write(&receiver, &frame, session) == DELIVERY_EMPTY);
    session.identity.salt--;
    CHECK(delivery_read(&receiver, &event, session) == DELIVERY_OK);
    /* Each arrival is acknowledged once, including a repeat. */
    for (size_t i = 0; i < 2; i++) {
        CHECK(delivery_write(&receiver, &frame, session) == DELIVERY_OK);
        CHECK(frame.size == PACKET_ROUTE_BYTES + PACKET_HEADER_BYTES);
        CHECK(delivery_write(&receiver, &frame, session) == DELIVERY_EMPTY);
        CHECK(delivery_read(&receiver, &event, session) == DELIVERY_OK);
    }
    /* A send-only end cannot hold a message, and the first error is final. */
    CHECK(delivery_take(&receiver, &message, 0) == DELIVERY_ERR_SPACE);
    CHECK(delivery_read(&receiver, &event, session) == DELIVERY_ERR_SPACE);
    CHECK(delivery_send(&receiver, message) == DELIVERY_ERR_SPACE);
    puts("PASS delivery acknowledgements, ownership and errors");
}

static void test_short_piece(void)
{
    static delivery_t receiver;
    uint8_t storage[SMALL];
    delivery_cfg_t cfg = {
        .storage = storage, .capacity = sizeof(storage), .transfer_ms = TRANSFER_MS,
        .retry_ms = RETRY_MS, .route = CLIENT_RELIABLE
    };
    CHECK(delivery_init(&receiver, cfg) == DELIVERY_OK);
    delivery_session_t session = {.identity = {.protocol = PROTOCOL, .version = 1, .salt = 3}};
    net_event_t event = {.kind = NET_DATAGRAM, .bytes = {CLIENT_RELIABLE}};
    packet_stream_t stream = packet_writer(event.bytes + PACKET_ROUTE_BYTES, PACKET_BYTES);
    packet_message_t piece = {.size = 3};
    packet_ack_t ack = {0};
    CHECK(packet_frame(&stream, &piece, &ack, session.identity) == PACKET_OK);
    event.size = PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS;
    CHECK(delivery_read(&receiver, &event, session) == DELIVERY_OK);
    delivery_payload_t message = {0};
    CHECK(delivery_take(&receiver, &message, 0) == DELIVERY_ERR_FORMAT);
}
