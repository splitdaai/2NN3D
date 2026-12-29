/* server_delivery.c: a stalled transfer or full send queue must affect only its owner. */

#include "nn3d/server_main.h"
#include "server_test.h"

#include <string.h>

enum {
    BLOCKED,
    HEALTHY,
    PLAYERS,
    OPEN_TICK = 2,
    TICKS = 2 * NET_LOOP_PACKETS,
    TRANSFER_MS = 20,
    MESSAGE_BYTES = FRAGMENT_PAYLOAD + 1
};

/* The run ends before the first keepalive. Each due retry fits in one tick. */
static const float STEP_S = 0.002f;
static const uint8_t MESSAGE[MESSAGE_BYTES] = {SERVER_TEST_INPUT};
static const delivery_cfg_t ROUTE = {
    .transfer_ms = TRANSFER_MS, .retry_ms = 1, .route = CLIENT_RELIABLE
};

typedef struct {
    server_t server;
    net_t *links[PLAYERS][TEST_SIDES];
    server_test_peer_t clients[PLAYERS];
    server_client_t blocked;
    delivery_t routes[PLAYERS];
    uint8_t storage[MESSAGE_BYTES];
    delivery_frame_t piece;
    uint64_t now_ns;
    uint64_t ticks;
    size_t inputs;
    size_t received;
    bool stall;
} fixture_t;

/* Keep the packet windows off the stack. */
static fixture_t fixture;

/* Run the dedicated scheduler on two independent loopback links. */
static void run_case(bool stall);
/* Read the deterministic clock. */
static server_status_t read_time(void *context, uint64_t *out);
/* Advance to the next poll without wall clock waits. */
static server_status_t advance_time(void *context, uint64_t duration);
/* Stop after both clients have had enough time to fill a receive queue. */
static bool finished(void *context);
/* Attach routes on admission, count inputs and drive the simulated players each tick. */
static void record(void *context, const server_event_t *event);
/* Queue one byte for repeated delivery or prepare an incomplete upload. */
static void attach(fixture_t *test, const server_client_t *client);
/* Drain the healthy player, leaving the other unread or repeating its first piece. */
static void play(fixture_t *test);

int main(void)
{
    run_case(true);
    run_case(false);
    puts("PASS a stalled upload and a full send queue leave the other player running");
    return EXIT_SUCCESS;
}

static void run_case(bool stall)
{
    static const server_hooks_t hooks = {.event = record};
    static const server_time_hooks_t clock = {
        .now = read_time, .sleep = advance_time, .stop = finished
    };
    fixture_t *test = &fixture;
    memset(test, 0, sizeof(*test));
    test->stall = stall;
    for (size_t i = 0; i < PLAYERS; i++) {
        CHECK(net_loop_create(test->links[i], &(net_loop_config_t){.seed = TEST_SEED}) == NET_OK);
        server_test_start(&test->clients[i], test->links[i][TEST_CLIENT]);
    }
    server_app_t app = {
        .cfg = {
            .timestep = {.step_s = STEP_S, .max_frame_s = STEP_S, .max_steps = 1},
            .capacity = PLAYERS, .messages_per_client = 1, .messages_per_tick = PLAYERS,
            .hooks = &hooks, .context = test, .admission = server_test_admission()
        },
        .sessions = &test->server, .poll_budget = NET_LOOP_PACKETS,
        .udp = test->links[BLOCKED][TEST_SERVER], .websocket = test->links[HEALTHY][TEST_SERVER]
    };
    server_stats_t stats = {0};
    CHECK(server_run(&app, &stats, (server_time_t){&clock, test}) == SERVER_OK);
    CHECK(stats.ticks == TICKS && test->inputs == TICKS - OPEN_TICK);
    CHECK(test->received == TICKS - OPEN_TICK + 1 && test->routes[HEALTHY].fault == DELIVERY_OK);
    if (stall) {
        CHECK(test->routes[BLOCKED].fault == DELIVERY_ERR_TIMEOUT);
    } else {
        CHECK(net_send(app.udp, test->blocked.peer, NULL, 0) == NET_DROPPED);
        CHECK(test->routes[BLOCKED].fault == DELIVERY_OK);
    }
    for (size_t i = 0; i < PLAYERS; i++) {
        net_destroy(test->links[i][TEST_CLIENT]);
        net_destroy(test->links[i][TEST_SERVER]);
    }
}

static server_status_t read_time(void *context, uint64_t *out)
{
    const fixture_t *test = context;
    *out = test->now_ns;
    return SERVER_OK;
}

static server_status_t advance_time(void *context, uint64_t duration)
{
    fixture_t *test = context;
    test->now_ns += duration;
    return SERVER_OK;
}

static bool finished(void *context)
{
    const fixture_t *test = context;
    return test->ticks >= TICKS;
}

static void record(void *context, const server_event_t *event)
{
    fixture_t *test = context;
    if (event->kind == SERVER_JOIN)
        attach(test, &event->client);
    if (event->kind == SERVER_MESSAGE) {
        CHECK(event->client.source.endpoint == test->links[HEALTHY][TEST_SERVER]);
        CHECK(event->size == 1 && event->bytes[0] == SERVER_TEST_INPUT);
        test->inputs++;
    }
    if (event->kind != SERVER_TICK)
        return;
    test->ticks++;
    if (test->ticks == 1) {
        for (size_t i = 0; i < PLAYERS; i++)
            server_test_answer(&test->clients[i], false);
        return;
    }
    if (test->ticks == OPEN_TICK) {
        for (size_t i = 0; i < PLAYERS; i++)
            server_test_open(&test->clients[i]);
    }
    play(test);
}

static void attach(fixture_t *test, const server_client_t *client)
{
    bool blocked = client->source.endpoint == test->links[BLOCKED][TEST_SERVER];
    if (blocked)
        test->blocked = *client;
    delivery_t *route = &test->routes[blocked ? BLOCKED : HEALTHY];
    delivery_cfg_t cfg = ROUTE;
    if (blocked && test->stall) {
        cfg.storage = test->storage;
        cfg.capacity = sizeof(test->storage);
    }
    CHECK(server_attach_delivery(&test->server, client->ref, route, cfg) == SERVER_OK);
    if (!cfg.storage) {
        CHECK(delivery_send(route, (delivery_payload_t){MESSAGE, 1}) == DELIVERY_OK);
        return;
    }
    static delivery_t sender;
    delivery_session_t session = {.identity = client->identity};
    CHECK(delivery_init(&sender, ROUTE) == DELIVERY_OK);
    CHECK(delivery_send(&sender, (delivery_payload_t){MESSAGE, sizeof(MESSAGE)}) == DELIVERY_OK);
    CHECK(delivery_write(&sender, &test->piece, session) == DELIVERY_OK);
}

static void play(fixture_t *test)
{
    server_test_peer_t *healthy = &test->clients[HEALTHY];
    net_event_t event = {0};
    CHECK(net_poll(healthy->endpoint, &event) == NET_OK && event.bytes[0] == CLIENT_RELIABLE);
    test->received++;
    server_test_send(healthy, false);
    if (!test->stall)
        return;
    delivery_payload_t message = {0};
    uint64_t now_ms = (uint64_t)test->server.elapsed_ms;
    delivery_status_t status = delivery_take(&test->routes[BLOCKED], &message, now_ms);
    CHECK(status == DELIVERY_EMPTY || status == DELIVERY_ERR_TIMEOUT);
    /* Continue after timeout to exercise the runner's receive path on a failed route. */
    server_test_peer_t *peer = &test->clients[BLOCKED];
    CHECK(net_send(peer->endpoint, peer->session.peer, test->piece.bytes, test->piece.size)
          == NET_OK);
}
