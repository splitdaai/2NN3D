/* Verify frame reconstruction on both ends of a seeded datagram link. */
#include <inttypes.h>
#include <math.h>
#include <string.h>

#include "nn3d/net.h"
#include "nn3d/snapshot.h"
#include "snapshot_check.h"

enum {
    ENTITIES = 100,
    STRIDE = 8,
    STATE_BYTES = ENTITIES * STRIDE,
    FULL_BYTES = SNAPSHOT_HEADER_BYTES + STATE_BYTES,
    RING_BYTES = SNAPSHOT_HISTORY * STATE_BYTES,
    DELAY_MS = 5,
    FRAMES = 200,
    STEP_MS = 10,
    JITTER_MS = 100,
    DRAIN = 12,
    LOSS = NET_RATE_SCALE / 10,
    RECOVERY_SEED = 42,
    DELAY_SEED = 413,
    LOST_AT = 2,
    RESEND_AT = LOST_AT + 1,
    LAST_TICK = RESEND_AT + 1
};
_Static_assert(FRAMES <= UINT8_MAX, "Feedback uses one byte");

typedef struct {
    net_t *link[2];
    net_peer_t server;
    net_peer_t client;
    uint32_t ack;
    uint32_t last;
    uint32_t applied;
    uint32_t stale;
    uint32_t deltas;
} test_snapshot_roundtrip_t;

static const snapshot_layout_t LAYOUT = {.type = 0x1234, .count = ENTITIES, .stride = STRIDE};
/* Avoid retaining several whole histories on the WebAssembly test stack. */
static snapshot_t sender;
static snapshot_t receiver;
static uint8_t sent[RING_BYTES];
static uint8_t received[RING_BYTES];
static uint8_t source[SNAPSHOT_HISTORY][STATE_BYTES];
static uint8_t before[RING_BYTES];
static uint8_t state[STATE_BYTES];
static uint8_t wire[FULL_BYTES + 1];

/* Initialize independent histories for a new stream without feedback. */
static void test_snapshot_reset(void);

/* Encode into the shared datagram with explicit capacity. */
static snapshot_status_t test_snapshot_write(size_t *size, uint32_t tick,
                                             const uint32_t *ack, size_t limit);

/* Verify the sender retained an exact copy at this tick. */
static size_t test_snapshot_encode(uint32_t tick, const uint32_t *ack);

/* Compare every slot and the published tick against the input. */
static void test_snapshot_apply(size_t size, uint32_t tick);

/* A rejection must preserve even the unused history slots. */
static void test_snapshot_reject(size_t size, snapshot_status_t expected);

/* Check capacity errors and the single-byte fallback. */
static void test_snapshot_small(void);

/* Check a sparse edit at the far end of one hundred slots. */
static void test_snapshot_sparse(void);

/* Verify the history boundary, half-range ordering and tick rollover. */
static void test_snapshot_ticks(void);

/* Reject malformed lengths, masks and baselines before accepting the original. */
static void test_snapshot_corrupt(void);

/* An empty client history must request a fresh full state. */
static void test_snapshot_recover_tick(test_snapshot_roundtrip_t *run, uint32_t tick);

/* Open a link and pin the handles on their respective endpoints. */
static void test_snapshot_open(test_snapshot_roundtrip_t *run, net_loop_config_t cfg);

/* Check withholding feedback and stalling longer than the frame history. */
static void test_snapshot_recovery(void);

/* Check transport metadata and the latest acknowledged tick. */
static void test_snapshot_feedback(test_snapshot_roundtrip_t *run);

/* Compare each accepted frame against its retained source state. */
static void test_snapshot_compare(test_snapshot_roundtrip_t *run,
                                  const net_event_t *event, uint32_t tick);

/* Run a single simulation step on both ends of the lossy link. */
static void test_snapshot_loss_step(test_snapshot_roundtrip_t *run, uint32_t tick);

/* Exercise delay, jitter and loss on both the data and feedback paths. */
static void test_snapshot_delayed(void);

/* Reject invalid sample arguments without clearing earlier counters. */
static void test_snapshot_statistics(void);

/* Accept exactly the expected state, including the final slot. */
static bool test_snapshot_policy(const uint8_t *input, snapshot_layout_t layout,
                                  const void *context);

/* Reject a mismatched state first, then accept the identical frame. */
static void test_snapshot_checked_step(uint32_t tick, snapshot_scratch_t temporary,
                                       snapshot_check_t check);

/* Exercise read-only validation of a full frame and a reconstructed delta. */
static void test_snapshot_checked(void);

int main(void)
{
    test_snapshot_small();
    test_snapshot_sparse();
    test_snapshot_ticks();
    test_snapshot_corrupt();
    test_snapshot_recovery();
    test_snapshot_delayed();
    test_snapshot_statistics();
    test_snapshot_checked();
    puts("PASS snapshot layout, recovery, wrap and transactional decode");
    return EXIT_SUCCESS;
}

static void test_snapshot_reset(void)
{
    CHECK(snapshot_storage_bytes(LAYOUT) == sizeof(sent));
    CHECK(snapshot_init(&sender, LAYOUT, sent, sizeof(sent)) == SNAPSHOT_OK);
    CHECK(snapshot_init(&receiver, LAYOUT, received, sizeof(received)) == SNAPSHOT_OK);
    CHECK(snapshot_latest(&receiver, NULL) == NULL);
    for (size_t i = 0; i < sizeof(state); i++)
        state[i] = (uint8_t)i;
}

static snapshot_status_t test_snapshot_write(size_t *size, uint32_t tick,
                                             const uint32_t *ack, size_t limit)
{
    snapshot_output_t output = {.bytes = wire, .capacity = limit, .written = size};
    snapshot_tick_t stamp = {.tick = tick, .ack = ack};
    snapshot_view_t input = {.bytes = state, .size = sender.state_bytes};
    return snapshot_encode(&sender, output, stamp, input);
}

static size_t test_snapshot_encode(uint32_t tick, const uint32_t *ack)
{
    size_t size = 0;
    CHECK(test_snapshot_write(&size, tick, ack, sizeof(wire)) == SNAPSHOT_OK);
    uint32_t latest = 0;
    const uint8_t *saved = snapshot_latest(&sender, &latest);
    CHECK(saved != NULL && latest == tick && memcmp(saved, state, sizeof(state)) == 0);
    return size;
}

static void test_snapshot_apply(size_t size, uint32_t tick)
{
    CHECK(snapshot_decode(&receiver, wire, size) == SNAPSHOT_OK);
    uint32_t latest = 0;
    const uint8_t *saved = snapshot_latest(&receiver, &latest);
    CHECK(saved != NULL && latest == tick && memcmp(saved, state, sizeof(state)) == 0);
}

static void test_snapshot_reject(size_t size, snapshot_status_t expected)
{
    uint8_t metadata[sizeof(receiver)] = {0};
    memcpy(before, received, sizeof(before));
    memcpy(metadata, &receiver, sizeof(metadata));
    CHECK(snapshot_decode(&receiver, wire, size) == expected);
    CHECK(memcmp(metadata, &receiver, sizeof(metadata)) == 0);
    CHECK(memcmp(before, received, sizeof(before)) == 0);
}

static void test_snapshot_small(void)
{
    snapshot_layout_t layout = {.type = 1, .count = 1, .stride = 1};
    CHECK(snapshot_storage_bytes((snapshot_layout_t){0}) == 0);
    CHECK(snapshot_init(&sender, layout, sent, SNAPSHOT_HISTORY - 1) == SNAPSHOT_ERR_SPACE);
    CHECK(snapshot_init(&sender, layout, sent, SNAPSHOT_HISTORY) == SNAPSHOT_OK);
    size_t size = 19;
    wire[0] = 71;
    CHECK(test_snapshot_write(&size, 0, NULL, SNAPSHOT_HEADER_BYTES)
          == SNAPSHOT_ERR_SPACE);
    CHECK(size == 19 && wire[0] == 71 && snapshot_latest(&sender, NULL) == NULL);
    CHECK(test_snapshot_write(&size, 0, NULL, sizeof(wire)) == SNAPSHOT_OK);
    uint32_t ack = 0;
    CHECK(test_snapshot_write(&size, 1, &ack, sizeof(wire)) == SNAPSHOT_OK);
    CHECK(wire[0] == 0 && size == SNAPSHOT_HEADER_BYTES + 1);

    layout.count = 2;
    layout.stride = 4;
    CHECK(snapshot_init(&sender, layout, sent, sizeof(sent)) == SNAPSHOT_OK);
    CHECK(snapshot_init(&receiver, layout, received, sizeof(received)) == SNAPSHOT_OK);
    CHECK(test_snapshot_write(&size, 0, NULL, sizeof(wire)) == SNAPSHOT_OK);
    CHECK(snapshot_decode(&receiver, wire, size) == SNAPSHOT_OK);
    state[7] = 1;
    CHECK(test_snapshot_write(&size, 1, &ack, sizeof(wire)) == SNAPSHOT_OK);
    CHECK(size == SNAPSHOT_HEADER_BYTES + 5 && wire[SNAPSHOT_HEADER_BYTES] == 2);
    CHECK(snapshot_decode(&receiver, wire, size) == SNAPSHOT_OK);
    CHECK(memcmp(snapshot_latest(&receiver, NULL), state, 8) == 0);
}

static void test_snapshot_sparse(void)
{
    test_snapshot_reset();
    uint32_t ack = 0;
    size_t full = test_snapshot_encode(ack, NULL);
    CHECK(full == FULL_BYTES && wire[2] == 0x34 && wire[3] == 0x12);
    test_snapshot_apply(full, ack);
    size_t idle = test_snapshot_encode(1, &ack);
    CHECK(idle == 27 && idle < 32);
    test_snapshot_apply(idle, 1);
    state[STATE_BYTES - 1] ^= 1;
    size_t sparse = test_snapshot_encode(2, &ack);
    CHECK(sparse == 35 && sparse * 20 < full);
    test_snapshot_apply(sparse, 2);
    /* Still acknowledge tick zero. The final slot reverted, so it must come from tick zero. */
    state[STATE_BYTES - 1] ^= 1;
    state[0] ^= 1;
    test_snapshot_apply(test_snapshot_encode(3, &ack), 3);
    memset(state, 0, sizeof(state));
    CHECK(test_snapshot_encode(4, &ack) == full && wire[0] == 0);
    test_snapshot_apply(full, 4);
    printf("100 slots of 8 bytes: full %zu, idle %zu, one changed %zu\n", full, idle, sparse);
}

static void test_snapshot_ticks(void)
{
    test_snapshot_reset();
    uint32_t ack = UINT32_MAX;
    test_snapshot_apply(test_snapshot_encode(ack, NULL), ack);
    size_t size = test_snapshot_encode(0, &ack);
    CHECK(size < FULL_BYTES);
    test_snapshot_apply(size, 0);
    test_snapshot_reject(size, SNAPSHOT_ERR_ORDER);
    size_t written = 0;
    CHECK(test_snapshot_write(&written, ack, NULL, sizeof(wire))
          == SNAPSHOT_ERR_ORDER);
    CHECK(test_snapshot_write(&written, UINT32_C(0x80000000), NULL, sizeof(wire)) ==
          SNAPSHOT_ERR_ORDER);
    size = test_snapshot_encode(SNAPSHOT_HISTORY - 2, &ack);
    CHECK(size < FULL_BYTES);
    test_snapshot_apply(size, SNAPSHOT_HISTORY - 2);
    CHECK(test_snapshot_encode(SNAPSHOT_HISTORY - 1, &ack) == FULL_BYTES);
    test_snapshot_apply(FULL_BYTES, SNAPSHOT_HISTORY - 1);
    ack = SNAPSHOT_HISTORY - 3; /* Tick skipped by the sender. */
    CHECK(test_snapshot_encode(SNAPSHOT_HISTORY, &ack) == FULL_BYTES);
    ack = SNAPSHOT_HISTORY + 2;
    CHECK(test_snapshot_encode(SNAPSHOT_HISTORY + 1, &ack) == FULL_BYTES);
    CHECK(test_snapshot_encode(SNAPSHOT_HISTORY + 2, &ack) == FULL_BYTES);
}

static void test_snapshot_corrupt(void)
{
    test_snapshot_reset();
    uint32_t ack = 8;
    size_t full = test_snapshot_encode(ack, NULL);
    for (size_t n = 0; n < full; n++)
        test_snapshot_reject(n, SNAPSHOT_ERR_FORMAT);
    test_snapshot_reject(full + 1, SNAPSHOT_ERR_FORMAT);
    const size_t bad[] = {0, 1, 2, 4, 10};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        wire[bad[i]] ^= 2;
        test_snapshot_reject(full, SNAPSHOT_ERR_FORMAT);
        wire[bad[i]] ^= 2;
    }
    test_snapshot_apply(full, ack);
    state[0]++;
    size_t delta = test_snapshot_encode(9, &ack);
    for (size_t n = 0; n < delta; n++)
        test_snapshot_reject(n, SNAPSHOT_ERR_FORMAT);
    test_snapshot_reject(delta + 1, SNAPSHOT_ERR_FORMAT);
    wire[SNAPSHOT_HEADER_BYTES + 12] = 0x80;
    test_snapshot_reject(delta, SNAPSHOT_ERR_FORMAT);
    wire[SNAPSHOT_HEADER_BYTES + 12] = 0;
    wire[SNAPSHOT_HEADER_BYTES] |= 2;
    test_snapshot_reject(delta, SNAPSHOT_ERR_FORMAT);
    wire[SNAPSHOT_HEADER_BYTES] = 1;
    wire[10] = 10;
    test_snapshot_reject(delta, SNAPSHOT_ERR_BASE);
    wire[10] = 9;
    test_snapshot_reject(delta, SNAPSHOT_ERR_BASE);
    wire[10] = 8;
    wire[6] = 8 + SNAPSHOT_HISTORY;
    test_snapshot_reject(delta, SNAPSHOT_ERR_BASE);
    wire[6] = 9;
    test_snapshot_apply(delta, 9);
}

static void test_snapshot_recover_tick(test_snapshot_roundtrip_t *run, uint32_t tick)
{
    state[tick]++;
    size_t size = test_snapshot_encode(tick, run->ack ? &run->ack : NULL);
    CHECK((size == FULL_BYTES) == (tick == 1 || tick == RESEND_AT));
    CHECK(net_send(run->link[0], run->server, wire, size) == NET_OK);
    CHECK(net_loop_advance(run->link[0], DELAY_MS) == NET_OK);
    net_event_t event = {0};
    CHECK(net_poll(run->link[1], &event) == NET_OK && event.kind == NET_DATAGRAM);
    if (tick == LOST_AT) {
        CHECK(snapshot_init(&receiver, LAYOUT, received, sizeof(received)) == SNAPSHOT_OK);
        CHECK(snapshot_decode(&receiver, event.bytes, event.size) == SNAPSHOT_ERR_BASE);
        CHECK(snapshot_latest(&receiver, NULL) == NULL);
        run->ack = 0;
        return;
    }
    CHECK(snapshot_decode(&receiver, event.bytes, event.size) == SNAPSHOT_OK);
    const uint8_t *decoded = snapshot_latest(&receiver, &run->ack);
    CHECK(decoded && run->ack == tick && !memcmp(decoded, state, sizeof(state)));
}

static void test_snapshot_open(test_snapshot_roundtrip_t *run, net_loop_config_t cfg)
{
    test_snapshot_reset();
    CHECK(net_loop_create(run->link, &cfg) == NET_OK);
    net_event_t event = {0};
    CHECK(net_poll(run->link[0], &event) == NET_OK && event.kind == NET_CONNECTED);
    run->server = event.peer;
    CHECK(net_poll(run->link[1], &event) == NET_OK && event.kind == NET_CONNECTED);
    run->client = event.peer;
}

static void test_snapshot_recovery(void)
{
    test_snapshot_roundtrip_t run = {0};
    net_loop_config_t cfg = {.seed = RECOVERY_SEED, .delay_ms = DELAY_MS};
    test_snapshot_open(&run, cfg);
    for (uint32_t tick = 1; tick <= LAST_TICK; tick++)
        test_snapshot_recover_tick(&run, tick);
    state[0]++;
    uint32_t resumed = run.ack + SNAPSHOT_HISTORY + 1;
    CHECK(test_snapshot_encode(resumed, &run.ack) == FULL_BYTES);
    test_snapshot_apply(FULL_BYTES, resumed);
    net_destroy(run.link[0]);
    net_destroy(run.link[1]);
}

static void test_snapshot_feedback(test_snapshot_roundtrip_t *run)
{
    net_event_t event = {0};
    for (size_t i = 0; i <= NET_LOOP_PACKETS; ++i) {
        net_status_t status = net_poll(run->link[0], &event);
        if (status == NET_EMPTY)
            return;
        CHECK(status == NET_OK && event.kind == NET_DATAGRAM && event.size == 1);
        if (event.bytes[0] > run->ack)
            run->ack = event.bytes[0];
    }
    CHECK(false);
}

static void test_snapshot_compare(test_snapshot_roundtrip_t *run,
                                  const net_event_t *event, uint32_t tick)
{
    snapshot_status_t result = snapshot_decode(&receiver, event->bytes, event->size);
    if (result == SNAPSHOT_ERR_ORDER) {
        run->stale++;
        return;
    }
    CHECK(result == SNAPSHOT_OK);
    uint32_t observed = 0;
    const uint8_t *decoded = snapshot_latest(&receiver, &observed);
    CHECK(decoded && observed > run->last && observed <= tick);
    CHECK(tick - observed < SNAPSHOT_HISTORY);
    CHECK(!memcmp(decoded, source[observed % SNAPSHOT_HISTORY], sizeof(state)));
    uint8_t feedback = (uint8_t)observed;
    CHECK(net_send(run->link[1], run->client, &feedback, sizeof(feedback)) == NET_OK);
    run->last = observed;
    run->applied++;
    if (event->size < FULL_BYTES)
        run->deltas++;
}

static void test_snapshot_loss_step(test_snapshot_roundtrip_t *run, uint32_t tick)
{
    CHECK(net_loop_advance(run->link[0], STEP_MS) == NET_OK);
    test_snapshot_feedback(run);
    if (tick <= FRAMES) {
        state[(tick % ENTITIES) * STRIDE]++;
        memcpy(source[tick % SNAPSHOT_HISTORY], state, sizeof(state));
        size_t bytes = test_snapshot_encode(tick, run->ack ? &run->ack : NULL);
        CHECK(net_send(run->link[0], run->server, wire, bytes) == NET_OK);
    }
    net_event_t event = {0};
    for (size_t i = 0; i <= NET_LOOP_PACKETS; ++i) {
        net_status_t status = net_poll(run->link[1], &event);
        if (status == NET_EMPTY)
            return;
        CHECK(status == NET_OK && event.kind == NET_DATAGRAM);
        test_snapshot_compare(run, &event, tick);
    }
    CHECK(false);
}

static void test_snapshot_delayed(void)
{
    test_snapshot_roundtrip_t run = {0};
    net_loop_config_t cfg = {
        .seed = DELAY_SEED, .delay_ms = DELAY_MS, .jitter_ms = JITTER_MS, .loss = LOSS
    };
    test_snapshot_open(&run, cfg);
    for (uint32_t tick = 1; tick <= FRAMES + DRAIN; tick++)
        test_snapshot_loss_step(&run, tick);
    CHECK(run.deltas > 0 && run.stale > 0 && run.applied + run.stale < FRAMES);
    printf("Lossy link: %" PRIu32 " applied, %" PRIu32 " deltas, %" PRIu32 " stale, "
           "%" PRIu32 " lost\n", run.applied, run.deltas, run.stale,
           FRAMES - run.applied - run.stale);
    net_destroy(run.link[0]);
    net_destroy(run.link[1]);
}

static void test_snapshot_statistics(void)
{
    snapshot_stats_t stats = {.sent = UINT64_MAX};
    snapshot_view_t view = {.bytes = wire, .size = SNAPSHOT_HEADER_BYTES};
    wire[0] = 0;
    CHECK(snapshot_count(NULL, view, true, 1) == SNAPSHOT_ERR_ARG);
    CHECK(snapshot_count(&stats, view, true, 1) == SNAPSHOT_ERR_RANGE);
    CHECK(snapshot_rates(&stats, NAN) == SNAPSHOT_ERR_ARG);
    CHECK(stats.sent == UINT64_MAX && !stats.last_bytes);
    wire[0] = UINT8_MAX;
    CHECK(snapshot_count(&stats, view, false, 1) == SNAPSHOT_ERR_FORMAT);
    CHECK(!stats.received && !stats.last_bytes);
    CHECK(snapshot_rates(&stats, 1) == SNAPSHOT_OK);
    CHECK(!stats.sent && stats.sent_per_second == (double)UINT64_MAX);
}

static bool test_snapshot_policy(const uint8_t *input, snapshot_layout_t layout,
                                  const void *context)
{
    if (!context || layout.type != LAYOUT.type || layout.count != LAYOUT.count ||
        layout.stride != LAYOUT.stride)
        return false;
    return !memcmp(input, context, sizeof(state));
}

static void test_snapshot_checked_step(uint32_t tick, snapshot_scratch_t temporary,
                                       snapshot_check_t check)
{
    uint32_t ack = 0;
    state[STATE_BYTES - 1]++;
    size_t n = test_snapshot_encode(tick, tick ? &ack : NULL);
    CHECK((n == FULL_BYTES) == (tick == 0));
    snapshot_view_t frame = {.bytes = wire, .size = n};
    memcpy(before, received, sizeof(before));
    state[0] ^= 1;
    CHECK(snapshot_decode_checked(&receiver, temporary, frame, check) == SNAPSHOT_ERR_FORMAT);
    CHECK(!memcmp(before, received, sizeof(before)));
    state[0] ^= 1;
    CHECK(snapshot_decode_checked(&receiver, temporary, frame, check) == SNAPSHOT_OK);
    CHECK(!memcmp(snapshot_latest(&receiver, NULL), state, sizeof(state)));
}

static void test_snapshot_checked(void)
{
    static const snapshot_policy_t expected = {.accept = test_snapshot_policy};
    snapshot_check_t check = {.policy = &expected, .context = state};
    uint8_t work[STATE_BYTES] = {0};
    snapshot_scratch_t temporary = {.bytes = work, .capacity = sizeof(work)};
    test_snapshot_reset();
    test_snapshot_checked_step(0, temporary, check);
    test_snapshot_checked_step(1, temporary, check);
}
