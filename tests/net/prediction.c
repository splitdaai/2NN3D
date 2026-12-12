/* Fixed-step tests with a real seeded link and no wall clock or sockets. */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/net.h"
#include "nn3d/prediction.h"

enum {
    TEST_TICKS = 600,
    TEST_RATE_HZ = 60,
    TEST_SECOND_MS = 1000,
    TEST_DELAY_MS = 200,
    TEST_LOSS_RATE = 500,
    TEST_SEED = 321,
    TEST_IMPULSE_AT = 200,
    TEST_IMPULSE_SIZE = 40,
    TEST_REDUNDANCY = 4,
    TEST_HOLD = 2,
    TEST_CHANGE_TICK = 2,
    TEST_REPEAT_END = TEST_HOLD + 1,
    TEST_NEXT_TICK = TEST_REPEAT_END + 2,
    TEST_REPLAY_END = 6,
    TEST_WRAP_POSITION = 80,
    TEST_FOLLOWUP = 5,
    TEST_LATCH = 2,
    TEST_DIRECTION_PERIOD = 3,
    TEST_BUTTON_PERIOD = 2,
    TEST_BYTE_SENTINEL = 0xa5,
    TEST_WIDTH_OFFSET = PREDICTION_HEADER_BYTES - 1,
    TEST_FULL_BYTES = PREDICTION_HEADER_BYTES + (PREDICTION_WINDOW - 1) * PREDICTION_COMMAND_BYTES,
    TEST_SEND_BYTES = PREDICTION_HEADER_BYTES + TEST_REDUNDANCY * PREDICTION_COMMAND_BYTES
};
static const double TEST_LATCH_ERROR = 1000.0;
static const int32_t TEST_STRIDE = 3;

#define CHECK(expr)                                                          \
    do {                                                                     \
        if (!(expr)) {                                                       \
            fprintf(stderr, "prediction:%d: %s\n", __LINE__, #expr);          \
            exit(EXIT_FAILURE);                                              \
        }                                                                    \
    } while (0)

typedef struct {
    int32_t x;
    int32_t latch;
} test_state_t;

/* This synthetic reply travels between two roles in a single process. */
typedef struct {
    uint16_t tick;
    uint16_t ack;
    test_state_t state;
} test_reply_t;

typedef struct {
    net_t *link;
    net_peer_t peer;
} test_endpoint_t;

/* The authority consumes commands after start. The client predicts from tick one. */
typedef struct {
    test_endpoint_t client;
    test_endpoint_t server;
    test_state_t expected[TEST_TICKS + 1];
    test_state_t actual;
    uint32_t start;
    uint32_t tail;
    uint32_t latency;
    uint32_t correction_at;
    uint32_t sent;
    uint32_t received;
    bool impulse;
} test_simulation_t;

/* Both histories outlive individual steps. Keep their storage off the WebAssembly stack. */
static prediction_t test_client;
static prediction_buffer_t test_server;
static test_state_t test_live;

/* An error on the threshold leaves the prediction untouched. */
static void test_prediction_threshold(test_state_t *expected);

/* Compare every retained state after changing the latch at the second tick. */
static void test_prediction_replay(test_state_t *expected);

/* Reject late replies, then accept a newer correction at the same acknowledgment. */
static void test_prediction_order(test_state_t *expected);

/* Replay one input through tick zero. */
static void test_prediction_wrap(void);

/* A full ring resumes at the rejected tick after the next acknowledgment. */
static void test_prediction_capacity(void);

/* The largest allowed pending suffix spans rollover exactly once. */
static void test_prediction_full_replay(void);

/* The first copy wins even when publication order crosses tick zero. */
static void test_prediction_queue(void);

/* Hold movement through loss while spending one action. */
static void test_prediction_press(void);

/* Reject invalid output views without changing the destination or reported length. */
static void test_prediction_output(void);

/* Recover both wrapped commands without replacing the already received input. */
static void test_prediction_packet(void);

/* With no game data only the mandatory fields of each pending command remain. */
static void test_prediction_compact(void);

/* Fill only the missing slots at a given record width. */
static void test_prediction_holes(size_t width);

/* Complete a repeatable round trip over an actual loopback transport. */
static void test_prediction_loop(uint32_t delay, uint32_t loss, bool impulse);

/* Start both roles at the same tick. */
static void test_prediction_reset(uint16_t tick, double threshold);

/* Produce axes, held buttons and one byte of custom input from a tick. */
static prediction_command_t test_prediction_command(uint16_t tick);

/* Advance the small integer controller by one command. */
static void test_prediction_step(void *state, const prediction_command_t *command,
                                 const void *context);

/* Check the amount of reused input through a hole in the ring. */
static void test_prediction_gap(uint16_t tick);

/* A repeated command retains its payload. Only actual arrivals can fire a press. */
static size_t test_prediction_press_at(uint16_t tick);

/* Fix the wire representation independently of platform endianness. */
static prediction_command_t test_prediction_first(prediction_output_t view);

/* A truncated pair must leave the previous queue intact. */
static void test_prediction_malformed(uint8_t *packet, size_t size);

/* Fill every queue slot with bytes the next lap must overwrite. */
static void test_prediction_prime(void);

/* Occupy alternate wrapped slots before redundant delivery. */
static prediction_command_t test_prediction_preload(size_t index, size_t width);

/* Return the peer announced by this end of the seeded link. */
static test_endpoint_t test_prediction_open(net_t *link);

/* Advance simulated milliseconds from exact integer step boundaries. */
static void test_prediction_tick(test_simulation_t *simulation, uint32_t tick);

/* Check sampling over the entire session followed by one idle second. */
static void test_prediction_statistics(bool impulse);

/* A latch mismatch outranks every position difference in these fixtures. */
static double test_prediction_error(const uint8_t *saved, const void *authority,
                                    const void *context);

/* Run the local command immediately. Resend the tail to cover final packet loss. */
static void test_prediction_send(test_simulation_t *simulation, uint32_t tick);

/* Drain every input that reached the authority before this step. */
static void test_prediction_inputs(test_simulation_t *simulation);

/* Send the local fixture snapshot, repeating the final state during the tail. */
static void test_prediction_reply(test_simulation_t *simulation, uint32_t tick);

/* Accept all snapshots that reached the local client this tick. */
static void test_prediction_replies(net_t *link);

/* The first reply carrying the impulse must correct exactly the pending suffix. */
static void test_prediction_correction(const test_simulation_t *simulation, uint32_t tick);

/* Check the authoritative position and latch against the state at the same client tick. */
static void test_prediction_authority(test_simulation_t *simulation, uint32_t tick);

int main(void)
{
    test_state_t expected[TEST_REPLAY_END + 1] = {0};
    test_prediction_threshold(expected);
    test_prediction_replay(expected);
    test_prediction_order(expected);
    test_prediction_wrap();
    test_prediction_capacity();
    test_prediction_full_replay();
    test_prediction_queue();
    test_prediction_press();
    test_prediction_output();
    test_prediction_packet();
    test_prediction_compact();
    for (size_t width = 0; width <= PREDICTION_USER_BYTES; ++width)
        test_prediction_holes(width);
    test_prediction_loop(0, 0, false);
    test_prediction_loop(TEST_DELAY_MS, TEST_LOSS_RATE, false);
    test_prediction_loop(TEST_DELAY_MS, 0, true);
    return EXIT_SUCCESS;
}

static void test_prediction_threshold(test_state_t *expected)
{
    test_prediction_reset(0, 1);
    for (uint16_t i = 1; i <= TEST_REPLAY_END; ++i) {
        CHECK(prediction_push(&test_client, test_prediction_command(i)) == PREDICTION_OK);
        expected[i] = test_live;
    }
    prediction_command_t last = test_prediction_command(TEST_REPLAY_END);
    CHECK(prediction_push(&test_client, last) == PREDICTION_STALE);
    last.tick += 2;
    CHECK(prediction_push(&test_client, last) == PREDICTION_FUTURE);
    test_state_t small = expected[1];
    small.x++;
    CHECK(prediction_reconcile(&test_client, 1, 1, &small) == PREDICTION_OK);
    CHECK(!test_client.corrections && !test_client.replayed);
    CHECK(test_live.x == expected[TEST_REPLAY_END].x);
}

static void test_prediction_replay(test_state_t *expected)
{
    uint16_t ack = TEST_CHANGE_TICK;
    expected[ack].x += TEST_IMPULSE_SIZE;
    expected[ack].latch = 1;
    CHECK(prediction_reconcile(&test_client, ack, ack, &expected[ack]) == PREDICTION_OK);
    uint64_t pending = (uint64_t)TEST_REPLAY_END - ack;
    CHECK(test_client.corrections == 1 && test_client.replayed == pending);
    CHECK(!memcmp(test_client.entries[ack].state, &expected[ack], sizeof(test_live)));
    for (uint16_t i = ack + 1; i <= TEST_REPLAY_END; ++i) {
        expected[i] = expected[i - 1];
        prediction_command_t command = test_prediction_command(i);
        test_prediction_step(&expected[i], &command, &TEST_STRIDE);
        CHECK(!memcmp(test_client.entries[i].state, &expected[i], sizeof(test_live)));
    }
    CHECK(!memcmp(&test_live, &expected[TEST_REPLAY_END], sizeof(test_live)));
}

static void test_prediction_order(test_state_t *expected)
{
    test_state_t *last = &expected[TEST_REPLAY_END];
    CHECK(prediction_reconcile(&test_client, 2, 3, last) == PREDICTION_STALE);
    CHECK(prediction_reconcile(&test_client, 1, 4, last) == PREDICTION_STALE);
    CHECK(prediction_reconcile(&test_client, 3, 1, last) == PREDICTION_STALE);
    CHECK(prediction_reconcile(&test_client, 3, 7, last) == PREDICTION_FUTURE);
    CHECK(prediction_reconcile(&test_client, 3, 5, expected + 5) == PREDICTION_OK);
    CHECK(test_client.corrections == 1 && test_client.replayed == 4);
    CHECK(prediction_reconcile(&test_client, 4, TEST_REPLAY_END, last) == PREDICTION_OK);
    last->x += TEST_FOLLOWUP;
    CHECK(prediction_reconcile(&test_client, 5, TEST_REPLAY_END, last) == PREDICTION_OK);
    CHECK(test_client.corrections == 2 && test_live.x == last->x);
    CHECK(test_client.total_error == TEST_LATCH_ERROR + (double)TEST_FOLLOWUP);
}

static void test_prediction_wrap(void)
{
    test_prediction_reset(UINT16_MAX - 1, 0);
    CHECK(prediction_push(&test_client, test_prediction_command(UINT16_MAX)) == PREDICTION_OK);
    CHECK(prediction_push(&test_client, test_prediction_command(0)) == PREDICTION_OK);
    prediction_command_t recent[2] = {0};
    CHECK(prediction_recent(&test_client, recent, 2) == 2);
    CHECK(recent[0].tick == 0 && recent[1].tick == UINT16_MAX);
    test_state_t authority = {.x = TEST_WRAP_POSITION};
    CHECK(prediction_reconcile(&test_client, UINT16_MAX, UINT16_MAX, &authority) == PREDICTION_OK);
    CHECK(test_live.x == TEST_WRAP_POSITION - TEST_STRIDE && test_client.replayed == 1);
    authority = test_live;
    CHECK(prediction_reconcile(&test_client, 0, 0, &authority) == PREDICTION_OK);
    CHECK(prediction_recent(&test_client, recent, 2) == 0);
}

static void test_prediction_capacity(void)
{
    test_prediction_reset(0, 0);
    for (uint16_t i = 1; i < PREDICTION_WINDOW; ++i)
        CHECK(prediction_push(&test_client, test_prediction_command(i)) == PREDICTION_OK);
    test_state_t prior = test_live;
    prediction_command_t next = test_prediction_command(PREDICTION_WINDOW);
    CHECK(prediction_push(&test_client, next) == PREDICTION_FULL);
    CHECK(!memcmp(&test_live, &prior, sizeof(prior)));
    CHECK(prediction_reconcile(&test_client, 1, test_client.latest, &prior) == PREDICTION_OK);
    CHECK(prediction_push(&test_client, next) == PREDICTION_OK);
    prediction_config_t bad = test_client.config;
    bad.bytes = PREDICTION_STATE_BYTES + 1;
    CHECK(prediction_init(&test_client, &bad, 0) == PREDICTION_ERR_ARG);
    bad = test_client.config;
    bad.threshold = NAN;
    CHECK(prediction_init(&test_client, &bad, 0) == PREDICTION_ERR_ARG);
}

static void test_prediction_full_replay(void)
{
    const uint16_t ack = UINT16_MAX - PREDICTION_WINDOW / 2;
    test_prediction_reset(ack, 0);
    test_state_t authority = {.x = TEST_IMPULSE_SIZE, .latch = 1};
    test_state_t expected = authority;
    for (size_t i = 1; i < PREDICTION_WINDOW; ++i) {
        prediction_command_t command = test_prediction_command((uint16_t)(ack + i));
        CHECK(prediction_push(&test_client, command) == PREDICTION_OK);
        test_prediction_step(&expected, &command, &TEST_STRIDE);
    }
    CHECK(prediction_reconcile(&test_client, 1, ack, &authority) == PREDICTION_OK);
    CHECK(test_client.corrections == 1 && test_client.replayed == PREDICTION_WINDOW - 1);
    CHECK(!memcmp(&test_live, &expected, sizeof(test_live)));
    CHECK(prediction_reconcile(&test_client, 2, ack, &authority) == PREDICTION_OK);
    CHECK(test_client.corrections == 1 && test_client.replayed == PREDICTION_WINDOW - 1);
}

static void test_prediction_queue(void)
{
    test_prediction_reset(UINT16_MAX - 1, 0);
    prediction_command_t command = test_prediction_command(UINT16_MAX);
    command.forward = INT32_MAX;
    command.strafe = INT32_MIN;
    CHECK(prediction_push(&test_client, command) == PREDICTION_OK && test_live.x == TEST_STRIDE);
    CHECK(prediction_buffer_put(&test_server, test_prediction_command(0)) == PREDICTION_OK);
    CHECK(prediction_buffer_put(&test_server, command) == PREDICTION_OK);
    prediction_command_t copy = test_prediction_command(UINT16_MAX);
    CHECK(prediction_buffer_put(&test_server, copy) == PREDICTION_STALE);
    CHECK(prediction_buffer_take(&test_server, &command) == PREDICTION_OK);
    CHECK(command.tick == UINT16_MAX && command.forward == PREDICTION_AXIS_MAX);
    CHECK(command.strafe == -PREDICTION_AXIS_MAX);
    CHECK(prediction_buffer_take(&test_server, &command) == PREDICTION_OK && command.tick == 0);
    CHECK(prediction_buffer_put(&test_server, copy) == PREDICTION_STALE);
    prediction_command_t far = test_prediction_command(PREDICTION_WINDOW + 1);
    CHECK(prediction_buffer_put(&test_server, far) == PREDICTION_FUTURE);
    prediction_command_t edge = test_prediction_command(PREDICTION_WINDOW);
    CHECK(prediction_buffer_put(&test_server, edge) == PREDICTION_OK);
    for (uint16_t i = 1; i <= PREDICTION_WINDOW; ++i)
        test_prediction_gap(i);
    CHECK(test_server.missing == PREDICTION_WINDOW - 1 && test_server.repeats == TEST_HOLD);
    CHECK(prediction_buffer_put(&test_server, test_prediction_command(1)) == PREDICTION_STALE);
}

static void test_prediction_press(void)
{
    prediction_command_t first = {.tick = 1, .forward = 1, .buttons = 1, .user = {1}};
    prediction_command_t next = {.tick = TEST_NEXT_TICK, .forward = -1};
    CHECK(prediction_buffer_init(&test_server, 0, TEST_HOLD) == PREDICTION_OK);
    CHECK(prediction_buffer_put(&test_server, next) == PREDICTION_OK);
    CHECK(prediction_buffer_put(&test_server, first) == PREDICTION_OK);
    size_t presses = 0;
    for (uint16_t tick = 1; tick <= TEST_NEXT_TICK; tick++) {
        presses += test_prediction_press_at(tick);
        CHECK(presses == 1);
        if (tick == TEST_CHANGE_TICK) {
            first.tick = tick;
            CHECK(prediction_buffer_put(&test_server, first) == PREDICTION_STALE);
        }
    }
    CHECK(test_server.missing == TEST_NEXT_TICK - 2 && test_server.repeats == TEST_HOLD);
}

static void test_prediction_output(void)
{
    test_prediction_reset(0, 0);
    CHECK(prediction_push(&test_client, test_prediction_command(1)) == PREDICTION_OK);
    uint8_t packet[PREDICTION_HEADER_BYTES + PREDICTION_COMMAND_BYTES] = {0};
    const uint8_t untouched[sizeof(packet)] = {0};
    prediction_output_t output = {.bytes = packet, .capacity = sizeof(packet)};
    size_t size = sizeof(packet);
    CHECK(prediction_pack(&test_client, output, &size, 0) == PREDICTION_ERR_ARG);
    CHECK(prediction_pack(&test_client, output, NULL, 1) == PREDICTION_ERR_ARG);
    CHECK(prediction_pack(NULL, output, &size, 1) == PREDICTION_ERR_ARG);
    output.bytes = NULL;
    CHECK(prediction_pack(&test_client, output, &size, 1) == PREDICTION_ERR_ARG);
    output.bytes = packet;
    output.capacity = 0;
    CHECK(prediction_pack(&test_client, output, &size, 1) == PREDICTION_FULL);
    CHECK(size == sizeof(packet) && !memcmp(packet, untouched, sizeof(packet)));
}

static void test_prediction_packet(void)
{
    uint8_t packet[TEST_FULL_BYTES] = {0};
    prediction_output_t view = {.bytes = packet, .capacity = sizeof(packet)};
    test_prediction_reset(UINT16_MAX - 1, 0);
    prediction_command_t input = test_prediction_first(view);
    input.tick = 0;
    input.user[PREDICTION_USER_BYTES - 1] = 9;
    CHECK(prediction_push(&test_client, input) == PREDICTION_OK);
    size_t size = 0;
    CHECK(prediction_pack(&test_client, view, &size, TEST_REDUNDANCY) == PREDICTION_OK);
    CHECK(size == PREDICTION_HEADER_BYTES + 2 * PREDICTION_COMMAND_BYTES);
    test_prediction_malformed(packet, size);
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_OK);
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_STALE);
    prediction_command_t output = {0};
    CHECK(prediction_buffer_take(&test_server, &output) == PREDICTION_OK);
    CHECK(output.tick == UINT16_MAX && output.user[PREDICTION_USER_BYTES - 1] == 0);
    CHECK(prediction_buffer_take(&test_server, &output) == PREDICTION_OK);
    CHECK(output.tick == 0 && !memcmp(output.user, input.user, sizeof(input.user)));
    CHECK(output.forward == -PREDICTION_AXIS_MAX && output.strafe == PREDICTION_AXIS_MAX);
    CHECK(output.yaw == input.yaw && output.pitch == input.pitch);
    CHECK(output.buttons == input.buttons);
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_STALE);
}

static void test_prediction_compact(void)
{
    uint8_t packet[TEST_FULL_BYTES] = {0};
    prediction_output_t view = {.bytes = packet, .capacity = sizeof(packet)};
    test_prediction_reset(0, 0);
    for (uint16_t i = 1; i < PREDICTION_WINDOW; ++i)
        CHECK(prediction_push(&test_client, (prediction_command_t){.tick = i}) == PREDICTION_OK);
    size_t size = 0;
    CHECK(prediction_pack(&test_client, view, &size, SIZE_MAX) == PREDICTION_OK);
    const size_t bytes = (PREDICTION_WINDOW - 1) * PREDICTION_BASE_BYTES;
    CHECK(packet[TEST_WIDTH_OFFSET] == 0 && size == PREDICTION_HEADER_BYTES + bytes);
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_OK);
    for (uint16_t i = 1; i < PREDICTION_WINDOW; ++i) {
        prediction_command_t output = {0};
        CHECK(prediction_buffer_take(&test_server, &output) == PREDICTION_OK);
        CHECK(output.tick == i && !test_server.missing);
    }
}

static void test_prediction_holes(size_t width)
{
    test_prediction_reset(UINT16_MAX - 1, 0);
    test_prediction_prime();
    prediction_command_t expected[TEST_REDUNDANCY] = {0};
    for (size_t i = 0; i < TEST_REDUNDANCY; ++i)
        expected[i] = test_prediction_preload(i, width);
    uint8_t packet[TEST_SEND_BYTES] = {0};
    prediction_output_t view = {.bytes = packet, .capacity = sizeof(packet)};
    size_t size = 0;
    CHECK(prediction_pack(&test_client, view, &size, TEST_REDUNDANCY) == PREDICTION_OK);
    CHECK(packet[TEST_WIDTH_OFFSET] == width);
    /* Supply INT16_MIN on the oldest record, bypassing the sender's axis clamp. */
    size_t record = (size - PREDICTION_HEADER_BYTES) / TEST_REDUNDANCY;
    packet[size - record] = 0;
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_OK);
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_STALE);
    for (size_t i = 0; i < TEST_REDUNDANCY; ++i) {
        prediction_command_t got = {0};
        CHECK(prediction_buffer_take(&test_server, &got) == PREDICTION_OK);
        CHECK(got.tick == expected[i].tick && got.buttons == expected[i].buttons);
        CHECK(got.forward == expected[i].forward);
        CHECK(!memcmp(got.user, expected[i].user, sizeof(got.user)));
    }
    CHECK(!test_server.missing);
}

static void test_prediction_loop(uint32_t delay, uint32_t loss, bool impulse)
{
    test_prediction_reset(0, 0);
    net_t *link[2] = {0};
    net_loop_config_t cfg = {.seed = TEST_SEED, .delay_ms = delay, .loss = loss};
    CHECK(net_loop_create(link, &cfg) == NET_OK);
    uint32_t latency = delay * TEST_RATE_HZ / TEST_SECOND_MS;
    uint32_t tail = loss ? TEST_REDUNDANCY - 1 : 0;
    test_simulation_t run = {
        .client = test_prediction_open(link[0]), .server = test_prediction_open(link[1]),
        .latency = latency, .start = latency + tail, .tail = tail, .impulse = impulse,
        .correction_at = TEST_IMPULSE_AT + latency + tail + latency
    };
    uint32_t end = TEST_TICKS + run.start + tail + latency;
    for (uint32_t tick = 1; tick <= end; ++tick)
        test_prediction_tick(&run, tick);
    CHECK(test_client.acknowledged == TEST_TICKS && test_client.corrections == (uint64_t)impulse);
    CHECK(test_server.missing == 0);
    CHECK(loss ? run.received < run.sent : run.sent == run.received);
    CHECK(!memcmp(&test_live, &run.actual, sizeof(test_live)));
    test_prediction_statistics(impulse);
    printf("%" PRIu32 " ms one-way, %" PRIu32 " of %" PRIu32 " input packets lost, "
           "%d ticks, %" PRIu64 " corrections\n", delay, run.sent - run.received,
           run.sent, TEST_TICKS, test_client.corrections);
    net_destroy(link[0]);
    net_destroy(link[1]);
}

static void test_prediction_reset(uint16_t tick, double threshold)
{
    prediction_config_t cfg = {
        .state = &test_live, .bytes = sizeof(test_live), .context = &TEST_STRIDE,
        .step = test_prediction_step, .error = test_prediction_error, .threshold = threshold
    };
    test_live = (test_state_t){0};
    CHECK(prediction_init(&test_client, &cfg, tick) == PREDICTION_OK);
    CHECK(prediction_buffer_init(&test_server, tick, TEST_HOLD) == PREDICTION_OK);
}

static prediction_command_t test_prediction_command(uint16_t tick)
{
    int32_t sign = tick % TEST_DIRECTION_PERIOD ? 1 : -1;
    return (prediction_command_t){
        .tick = tick, .forward = sign * PREDICTION_AXIS_MAX,
        .buttons = tick % TEST_BUTTON_PERIOD, .user = {TEST_LATCH}
    };
}

static void test_prediction_step(void *state, const prediction_command_t *command,
                                 const void *context)
{
    test_state_t *player = state;
    int32_t direction = command->forward / PREDICTION_AXIS_MAX;
    player->x += *(const int32_t *)context * direction + player->latch;
    player->latch = command->buttons ? (int32_t)command->user[0] : 0;
}

static void test_prediction_gap(uint16_t tick)
{
    prediction_command_t command = {0};
    CHECK(prediction_buffer_take(&test_server, &command) == PREDICTION_OK);
    CHECK(command.tick == tick);
    if (tick <= TEST_HOLD)
        CHECK(command.forward == -PREDICTION_AXIS_MAX);
    else if (tick < PREDICTION_WINDOW)
        CHECK(command.forward == 0 && command.buttons == 0);
    else
        CHECK(command.forward == PREDICTION_AXIS_MAX);
}

static size_t test_prediction_press_at(uint16_t tick)
{
    prediction_command_t command = {0};
    CHECK(prediction_buffer_take(&test_server, &command) == PREDICTION_OK);
    CHECK(command.tick == tick && test_server.synthesized == (tick > 1 && tick < TEST_NEXT_TICK));
    if (tick <= TEST_REPEAT_END) {
        CHECK(command.forward == 1 && command.buttons == 1 && command.user[0] == 1);
    } else {
        CHECK(command.forward == (tick == TEST_NEXT_TICK ? -1 : 0));
        CHECK(!command.buttons && !command.user[0]);
    }
    return !test_server.synthesized && command.user[0] ? 1 : 0;
}

static prediction_command_t test_prediction_first(prediction_output_t view)
{
    size_t size = view.capacity;
    CHECK(prediction_pack(&test_client, view, &size, TEST_REDUNDANCY) == PREDICTION_OK);
    CHECK(size == 0);
    prediction_command_t input = {
        .tick = UINT16_MAX, .forward = INT32_MIN, .strafe = INT32_MAX,
        .yaw = INT16_MIN, .pitch = INT16_MAX, .buttons = 0x87654321, .user = {17}
    };
    CHECK(prediction_push(&test_client, input) == PREDICTION_OK);
    const uint8_t first[] = {255, 255, 1, 1, 1, 128, 255, 127, 0, 128, 255, 127,
                             33, 67, 101, 135, 17};
    prediction_output_t prefix = {.bytes = view.bytes, .capacity = sizeof(first) - 1};
    memset(view.bytes, TEST_BYTE_SENTINEL, view.capacity);
    CHECK(prediction_pack(&test_client, prefix, &size, 1) == PREDICTION_FULL);
    CHECK(view.bytes[0] == TEST_BYTE_SENTINEL && size == 0);
    prefix.capacity = sizeof(first);
    CHECK(prediction_pack(&test_client, prefix, &size, 1) == PREDICTION_OK);
    CHECK(size == sizeof(first) && !memcmp(first, view.bytes, size));
    CHECK(prediction_buffer_receive(&test_server, view.bytes, size) == PREDICTION_OK);
    return input;
}

static void test_prediction_malformed(uint8_t *packet, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        CHECK(prediction_buffer_receive(&test_server, packet, i) == PREDICTION_ERR_ARG);
    CHECK(prediction_buffer_receive(&test_server, packet, size + 1) == PREDICTION_ERR_ARG);
    packet[TEST_WIDTH_OFFSET]++;
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_ERR_ARG);
    packet[TEST_WIDTH_OFFSET]--;
    packet[0] = PREDICTION_WINDOW;
    CHECK(prediction_buffer_receive(&test_server, packet, size) == PREDICTION_FUTURE);
    packet[0] = 0;
    CHECK(!test_server.present[0]);
}

static void test_prediction_prime(void)
{
    uint16_t prior = UINT16_MAX - 1 - PREDICTION_WINDOW;
    CHECK(prediction_buffer_init(&test_server, prior, 0) == PREDICTION_OK);
    for (uint16_t i = 1; i <= PREDICTION_WINDOW; ++i) {
        prediction_command_t old = {.tick = (uint16_t)(prior + i)};
        memset(old.user, 1, sizeof(old.user));
        CHECK(prediction_buffer_put(&test_server, old) == PREDICTION_OK);
        CHECK(prediction_buffer_take(&test_server, &old) == PREDICTION_OK);
    }
}

static prediction_command_t test_prediction_preload(size_t index, size_t width)
{
    uint16_t tick = (uint16_t)(UINT16_MAX + index);
    prediction_command_t input = {.tick = tick, .buttons = 1};
    if (index == 0) {
        input.forward = -PREDICTION_AXIS_MAX;
        if (width)
            input.user[width - 1] = 1;
    }
    CHECK(prediction_push(&test_client, input) == PREDICTION_OK);
    if (index % TEST_BUTTON_PERIOD) {
        input.buttons = 0;
        input.user[0] = TEST_LATCH;
        CHECK(prediction_buffer_put(&test_server, input) == PREDICTION_OK);
    }
    return input;
}

static test_endpoint_t test_prediction_open(net_t *link)
{
    net_event_t event = {0};
    CHECK(net_poll(link, &event) == NET_OK && event.kind == NET_CONNECTED);
    return (test_endpoint_t){.link = link, .peer = event.peer};
}

static void test_prediction_tick(test_simulation_t *simulation, uint32_t tick)
{
    test_prediction_send(simulation, tick);
    test_prediction_inputs(simulation);
    test_prediction_reply(simulation, tick);
    test_prediction_replies(simulation->client.link);
    test_prediction_correction(simulation, tick);
    uint32_t end = tick * TEST_SECOND_MS / TEST_RATE_HZ;
    uint32_t begin = (tick - 1) * TEST_SECOND_MS / TEST_RATE_HZ;
    CHECK(net_loop_advance(simulation->client.link, end - begin) == NET_OK);
}

static void test_prediction_statistics(bool impulse)
{
    prediction_stats_t stats = {0};
    double seconds = (double)TEST_TICKS / (double)TEST_RATE_HZ;
    CHECK(prediction_sample(&stats, &test_client, &test_server, 0) == PREDICTION_ERR_ARG);
    CHECK(prediction_sample(&stats, &test_client, &test_server, seconds) == PREDICTION_OK);
    CHECK(stats.mean_error == (impulse ? (double)TEST_IMPULSE_SIZE : 0));
    CHECK(stats.corrections_per_s == (impulse ? 1 / seconds : 0) && stats.repeats == 0);
    CHECK(prediction_sample(&stats, &test_client, &test_server, 1) == PREDICTION_OK);
    CHECK(stats.mean_error == 0 && stats.corrections_per_s == 0);
}

static double test_prediction_error(const uint8_t *saved, const void *authority,
                                    const void *context)
{
    (void)context;
    test_state_t old = {0};
    memcpy(&old, saved, sizeof(old));
    const test_state_t *now = authority;
    return old.latch != now->latch ? TEST_LATCH_ERROR : fabs((double)old.x - now->x);
}

static void test_prediction_send(test_simulation_t *simulation, uint32_t tick)
{
    if (tick <= TEST_TICKS) {
        prediction_command_t command = test_prediction_command((uint16_t)tick);
        CHECK(prediction_push(&test_client, command) == PREDICTION_OK);
        simulation->expected[tick] = test_live;
    }
    if (tick > TEST_TICKS + simulation->tail)
        return;
    uint8_t packet[TEST_SEND_BYTES] = {0};
    prediction_output_t view = {.bytes = packet, .capacity = sizeof(packet)};
    size_t bytes = 0;
    CHECK(prediction_pack(&test_client, view, &bytes, TEST_REDUNDANCY) == PREDICTION_OK);
    if (tick == TEST_REDUNDANCY && simulation->latency)
        CHECK(bytes == PREDICTION_HEADER_BYTES + TEST_REDUNDANCY * (PREDICTION_BASE_BYTES + 1));
    test_endpoint_t from = simulation->client;
    CHECK(net_send(from.link, from.peer, packet, bytes) == NET_OK);
    simulation->sent++;
}

static void test_prediction_inputs(test_simulation_t *simulation)
{
    net_event_t event = {0};
    net_t *server = simulation->server.link;
    for (size_t i = 0; i <= NET_LOOP_PACKETS; ++i) {
        net_status_t status = net_poll(server, &event);
        if (status == NET_EMPTY)
            return;
        CHECK(status == NET_OK && event.kind == NET_DATAGRAM);
        simulation->received++;
        prediction_status_t result = prediction_buffer_receive(&test_server, event.bytes,
                                                               event.size);
        CHECK(result == PREDICTION_OK || result == PREDICTION_STALE);
    }
    CHECK(false); /* Input queue exceeded the transport bound. */
}

static void test_prediction_reply(test_simulation_t *simulation, uint32_t tick)
{
    if (tick <= simulation->start)
        return;
    uint32_t last = TEST_TICKS + simulation->start;
    if (tick <= last)
        test_prediction_authority(simulation, tick);
    if (tick > last + simulation->tail)
        return;
    test_reply_t reply = {
        .tick = (uint16_t)tick, .ack = test_server.last, .state = simulation->actual
    };
    test_endpoint_t from = simulation->server;
    CHECK(net_send(from.link, from.peer, (const uint8_t *)&reply, sizeof(reply)) == NET_OK);
}

static void test_prediction_replies(net_t *link)
{
    net_event_t event = {0};
    for (size_t i = 0; i <= NET_LOOP_PACKETS; ++i) {
        net_status_t status = net_poll(link, &event);
        if (status == NET_EMPTY)
            return;
        CHECK(status == NET_OK && event.kind == NET_DATAGRAM);
        test_reply_t reply = {0};
        CHECK(event.size == sizeof(reply));
        memcpy(&reply, event.bytes, sizeof(reply));
        CHECK(prediction_reconcile(&test_client, reply.tick, reply.ack, &reply.state) ==
              PREDICTION_OK);
    }
    CHECK(false); /* Reply queue exceeded the transport bound. */
}

static void test_prediction_correction(const test_simulation_t *simulation, uint32_t tick)
{
    if (!simulation->impulse)
        return;
    CHECK(test_client.corrections == (uint64_t)(tick >= simulation->correction_at));
    if (tick != simulation->correction_at)
        return;
    CHECK(test_client.acknowledged == TEST_IMPULSE_AT);
    CHECK(test_client.replayed == simulation->correction_at - TEST_IMPULSE_AT);
    CHECK(test_client.total_error == (double)TEST_IMPULSE_SIZE);
    CHECK(test_live.x == simulation->expected[tick].x + TEST_IMPULSE_SIZE);
    CHECK(test_live.latch == simulation->expected[tick].latch);
}

static void test_prediction_authority(test_simulation_t *simulation, uint32_t tick)
{
    prediction_command_t command = {0};
    CHECK(prediction_buffer_take(&test_server, &command) == PREDICTION_OK);
    CHECK(command.tick == tick - simulation->start);
    test_prediction_step(&simulation->actual, &command, &TEST_STRIDE);
    if (simulation->impulse && command.tick == TEST_IMPULSE_AT)
        simulation->actual.x += TEST_IMPULSE_SIZE;
    test_state_t reference = simulation->expected[command.tick];
    if (simulation->impulse && command.tick >= TEST_IMPULSE_AT &&
        command.tick <= simulation->correction_at)
        reference.x += TEST_IMPULSE_SIZE;
    CHECK(!memcmp(&simulation->actual, &reference, sizeof(reference)));
}
