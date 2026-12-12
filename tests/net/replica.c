/* Exercise replication across two independent worlds and a seeded virtual network. */
#include <inttypes.h>
#include <math.h>
#include <string.h>

#include "nn3d/net.h"
#include "nn3d/packet_codec.h"
#include "nn3d/replica.h"
#include "nn3d/scene.h"
#include "../../src/core/snapshot_wire.h"
#include "snapshot_check.h"

enum {
    WORLD_COUNT = 200,
    SPARSE_COUNT = 100,
    PER_SEND = 50,
    MINOR_STRIDE = 8,
    ONE_RECORD = SNAPSHOT_HEADER_BYTES + MINOR_STRIDE,
    BUDGET = SNAPSHOT_HEADER_BYTES + PER_SEND * MINOR_STRIDE,
    FULL = SNAPSHOT_HEADER_BYTES + SPARSE_COUNT * MINOR_STRIDE,
    RESTART = 5,
    RESUME = RESTART + SNAPSHOT_HISTORY,
    MOTION_COUNT = 4,
    MOTION_TICKS = 500,
    DELAY_TICKS = 20,
    WARM_UP = 70,
    STEP_MS = 10,
    LINK_MS = 20,
    JITTER_MS = 100,
    SEND_INTERVAL = 16,
    FEEDBACK_LAG = 3,
    SLOW_SENDS = 24,
    ENDPOINTS = 2,
    TYPE_OFFSET = 2,
    COUNT_OFFSET = 4,
    DATA_ROUTE = PACKET_CONTROL + 1,
    OVERHEAD = PACKET_ROUTE_BYTES + PACKET_HEADER_BYTES,
    SENDS_PER_SECOND = PACKET_BUDGET_MS / (LINK_MS * ENDPOINTS),
    REFRESH_CYCLES = 4
};

typedef struct {
    uint64_t local_only;
    float amount;
    uint8_t flag;
} minor_t;

typedef struct {
    net_t *pair[ENDPOINTS];
    net_peer_t peers[ENDPOINTS];
} test_link_t;

typedef struct {
    uint32_t spawns;
    uint32_t leaves;
    bool exists;
} test_events_t;

typedef struct {
    scene_t scene;
    replica_binding_t bindings[MOTION_COUNT];
} test_world_t;

typedef struct {
    replica_item_t items[WORLD_COUNT];
    minor_t objects[WORLD_COUNT];
    uint32_t latest[WORLD_COUNT];
    size_t maximum;
    size_t bound;
    size_t limit;
    uint32_t ack;
    bool routed;
} test_budget_t;

typedef struct {
    test_link_t link;
    replica_track_t tracks[MOTION_COUNT];
    replica_clock_t clock;
    snapshot_stats_t stats;
    uint32_t ack;
    bool lossy;
} test_client_t;

typedef struct {
    vec3_t last[MOTION_COUNT];
    quat_t rotation[MOTION_COUNT];
    float minimum;
    float maximum;
    double error;
    double angle;
    double turn;
} test_motion_t;

typedef struct {
    packet_ack_t accepted;
    packet_budget_t budget[ENDPOINTS];
    size_t total[ENDPOINTS];
    uint64_t now_ms;
} test_traffic_t;

static const packet_identity_t SESSION = {.protocol = 73, .version = 1, .salt = 71};
static test_traffic_t traffic;
static const replica_playback_t PLAYBACK = {
    .ticks_per_second = 100, .delay_ticks = DELAY_TICKS, .extrapolation_ticks = 8
};
static const replica_view_t RANGE = {.enter_m = 10, .leave_m = 12};
static const replica_view_t UNIT = {.enter_m = 1, .leave_m = 1};
static const replica_field_t MINOR_FIELDS[] = {
    {.offset = offsetof(minor_t, amount), .kind = REPLICA_FLOAT,
     .extent = (float)INT16_MAX / (float)REPLICA_CENTIMETRES_PER_M},
    {.offset = offsetof(minor_t, flag), .kind = REPLICA_FLAG, .extent = 1}
};
static const replica_schema_t MINOR = {
    .type = 9, .object_bytes = sizeof(minor_t),
    .fields = MINOR_FIELDS, .count = sizeof(MINOR_FIELDS) / sizeof(MINOR_FIELDS[0])
};
static const float QUANTIZATION_LIMIT = 0.0051f;
static const uint64_t SENTINEL = 777;
static uint8_t sent[SNAPSHOT_HISTORY * NET_DATAGRAM_BYTES];
static uint8_t received[SNAPSHOT_HISTORY * NET_DATAGRAM_BYTES];
static uint8_t saved_history[sizeof(received)];
static uint8_t wire[NET_DATAGRAM_BYTES];
static uint8_t scratch[NET_DATAGRAM_BYTES];
static snapshot_t sender;
static snapshot_t receiver;

/* The suite is sequential. Keep the large fixtures off the default 64 KiB test stack. */
static test_budget_t crowd;
static test_world_t authoritative;
static test_world_t replicated;
static test_client_t playback;
static scene_t presentation;
static replica_pose_t truth[DELAY_TICKS + 1][MOTION_COUNT];

/* Return a layout that both endpoints can use. */
static snapshot_layout_t test_layout(const replica_schema_t *schema, size_t budget, size_t count);

/* Reset the two histories between independent runs. */
static void test_reset(snapshot_layout_t layout);

/* Allocate the deterministic duplex link and consume both connect events. */
static void test_start(test_link_t *link, snapshot_layout_t layout, uint32_t loss_seed);

/* Transfer a datagram with a clean link and one deterministic delay. */
static void test_transfer(test_link_t *link, net_event_t *event, size_t size);

/* Release both endpoints. */
static void test_stop(test_link_t *link);

/* Start a fresh minor-object queue using temporary encoding storage. */
static replica_queue_t test_queue(replica_item_t *items, size_t count);

/* Try a send into the common datagram buffer, including expected failures. */
static replica_status_t test_write(size_t *size, replica_queue_t *queue,
                                   snapshot_tick_t stamp, size_t limit);

/* Emit a frame and return its measured length. */
static size_t test_emit(replica_queue_t *queue, uint32_t tick, const uint32_t *ack, size_t limit);

/* Validate a minor-object datagram before exposing its contents. */
static replica_status_t test_receive(const uint8_t *data, size_t size);

/* Read one fixed-width row without changing application-owned fields. */
static void test_minor(uint32_t *id, replica_op_t *op, minor_t *copy, const uint8_t *row);

/* Find feedback for a previously accepted tick, or the empty receipt. */
static replica_receipt_t test_receipt(const replica_queue_t *queue, const uint32_t *ack);

/* Check when pending events turn into a single application-visible transition. */
static void test_deliver(test_events_t *events, replica_op_t op);

/* Include just the id chosen by this peer. */
static bool test_selected(void *context, uint32_t id, bool visible);

/* Keep independent bindings and prevent premature identity reuse through wrap. */
static void test_identity(void);

/* Two independent views can see the same id differently. */
static void test_policy(void);

/* Consume one distance change, losing the first departure in transit. */
static void test_transition(test_events_t *events, const replica_item_t *item,
                            const uint8_t *row, uint32_t tick);

/* Drop the original leave and consume the next retransmission. */
static void test_exchange(test_link_t *link, test_events_t *events, replica_queue_t *queue,
                          uint32_t tick);

/* Cross both distance thresholds and drop the first spawn acknowledgment. */
static void test_interest(void);

/* A late receipt for the wrong object or superseded transition must do nothing. */
static void test_pending(replica_op_t op, uint32_t index);

/* Return the actual decoded tick of each one-slot send. */
static uint32_t test_single(test_events_t *events, replica_queue_t *queue,
                            uint32_t tick, const uint32_t *ack);

/* Cross zero and delay accepted feedback by 48 ticks while two ids compete. */
static void test_slow_ack(void);

/* Refresh one item's pending operation with feedback from its queue. */
static replica_op_t test_watch(replica_item_t *item, const replica_queue_t *queue,
                               vec3_t position, const uint32_t *ack);

/* Distinguish irregular progress, a missed send and an old tick from another wrap. */
static void test_event_period(void);

/* A failed send has no effect on slot reuse or the first event tick. */
static void test_overflow(replica_queue_t *queue, uint32_t tick, const uint32_t *ack);

/* Track exact slot reuse with lost feedback and a superseding spawn. */
static void test_event_window(void);

/* An exact periodic send still matches after the queue evicts its tick. */
static void test_event_run(void);

/* Tick zero carried id 1 before wrap and only id 4 afterwards. */
static void test_event_alias(void);

/* Verify stable ordering at the priority ceiling and when slots idle. */
static void test_priority(void);

/* Check each row against the object and elapsed sends since its last appearance. */
static void test_refresh(test_budget_t *world, const uint8_t *row, uint32_t tick);

/* Initialize the two independent per-second budgets for the measured link. */
static void test_route_reset(void);

/* Serialize, charge and deliver one routed frame over the duplex simulator. */
static void test_route(test_link_t *link, packet_message_t *message, packet_ack_t *feedback,
                       size_t from);

/* Acknowledge only decoded snapshots. Cross the packet sequence wrap during the trace. */
static void test_round_trip(test_link_t *link, size_t size, uint32_t tick);

/* Measure payload and complete datagrams independently in both directions. */
static void test_total(size_t full, size_t sends);

/* Check the bound over all sliding windows, including objects absent from this packet. */
static void test_budget_step(test_budget_t *world, test_link_t *link,
                             replica_queue_t *queue, uint32_t tick);

/* Fill a queue of numbered minor objects with nonuniform flags. */
static void test_populate(replica_item_t *items, minor_t *objects, uint32_t count);

/* Use both the raw quota and one game packet's effective payload. */
static void test_budget(size_t budget, bool routed);

/* Reject unknown type, excess count and every truncated prefix atomically. */
static void test_prefixes(const uint8_t *data, size_t size);

/* Compare all entities and return the tick the client actually decoded. */
static uint8_t test_verify_sparse(const minor_t *objects, uint32_t tick);

/* Use the reverse direction to acknowledge or request a complete frame. */
static uint32_t test_feedback(test_link_t *link, const net_event_t *event,
                              const minor_t *objects, uint32_t tick);

/* Advance the sparse workload and measure the exact datagram before delivery. */
static void test_sparse_emit(test_link_t *link, net_event_t *event,
                             replica_queue_t *queue, uint32_t tick);

/* Recover after both a lost receiver history and a stall longer than the ring. */
static void test_sparse_link(void);

/* Reject overlapping fields, out-of-bounds offsets and invalid destinations. */
static void test_schema(void);

/* Keep bad visibility inputs distinct from legitimate skips. */
static void test_invalid_view(void);

/* Distinct ids with the same short hash must pass. True duplicates must fail both ways. */
static void test_collisions(void);

/* A bad last field must leave all outputs intact, including the first field. */
static void test_atomic_read(const uint8_t *row);

/* Reject broken headers and rows without committing any frame data. */
static void test_bad_full(size_t size);

/* Report accepted rates and reset the interval only after a good sample. */
static void test_rates(size_t size);

/* Try malformed full and delta frames between successful transfers. */
static void test_validation(void);

/* Check shortest-path rotation, a teleport and bounded extrapolation. */
static void test_sample(void);

/* Track the clock from a known initial latency error. */
static void test_converge(double round_trip);

/* Slew the estimate smoothly from either side, including a server tick wrap. */
static void test_clock(void);

/* Reverse one world's order to separate network identities from local handles. */
static void test_world(test_world_t *world, bool reverse);

/* Resolve a network id in one of the two live scenes. */
static size_t test_node(const test_world_t *world, uint32_t id);

/* Compare orientations even when the unit quaternions have opposite signs. */
static double test_angle(quat_t a, quat_t b);

/* Read any acknowledgments that arrived during this interval. */
static void test_acks(test_client_t *client);

/* Decode a row into its own track regardless of packet position. */
static void test_track(test_client_t *client, const uint8_t *row);

/* Observe one accepted snapshot and send the original tick back to the server. */
static void test_observe(test_client_t *client, snapshot_view_t frame);

/* Drain the network after one simulation step, ignoring reordered older ticks. */
static void test_drain(test_client_t *client);

/* Keep server truth for every tick including unsent midpoints. */
static void test_advance(test_world_t *server, replica_pose_t *poses, uint32_t tick);

/* Rotate row order every send so the decoder must use the ids. */
static void test_publish(test_client_t *client, replica_queue_t *queue,
                         const replica_pose_t *poses, uint32_t tick);

/* Drive the client's scene with the delayed poses and verify its velocities. */
static void test_present(test_world_t *world, const test_client_t *client,
                         const replica_pose_t *expected);

/* Bound per-frame movement and shortest rotation after warm-up. */
static void test_step(test_motion_t *motion, size_t i, vec3_t shown, quat_t rotation);

/* Accumulate the largest position and orientation errors. */
static void test_error(test_motion_t *motion, const replica_pose_t *expected,
                       vec3_t shown, quat_t rotation);

/* Compare the actual interpolated graph against the server history. */
static void test_compare(test_motion_t *motion, const test_world_t *world,
                         const replica_pose_t *expected, uint32_t tick);

/* Report clean quantization error, loss continuity and throughput over the whole trace. */
static void test_report(test_client_t *client, const test_motion_t *motion, uint32_t seed);

/* Run the full scene trace with clean or seeded lossy delivery. */
static void test_motion(uint32_t loss_seed);

int main(void)
{
    test_identity();
    test_policy();
    test_interest();
    test_slow_ack();
    test_event_period();
    test_event_window();
    test_event_run();
    test_event_alias();
    test_priority();
    test_budget(BUDGET, false);
    test_budget(PACKET_PAYLOAD, false);
    test_budget(PACKET_PAYLOAD, true);
    test_sparse_link();
    test_schema();
    test_invalid_view();
    test_collisions();
    test_validation();
    test_sample();
    test_clock();
    static const uint32_t seeds[] = {0, 719, 1, 5003, 65537, 0x2468ace1};
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); i++)
        test_motion(seeds[i]);
    puts("PASS replication");
    return EXIT_SUCCESS;
}

static snapshot_layout_t test_layout(const replica_schema_t *schema, size_t budget, size_t count)
{
    snapshot_layout_t layout = {0};
    CHECK(replica_layout(schema, &layout, budget, count) == REPLICA_OK);
    return layout;
}

static void test_reset(snapshot_layout_t layout)
{
    CHECK(snapshot_init(&sender, layout, sent, sizeof(sent)) == SNAPSHOT_OK);
    CHECK(snapshot_init(&receiver, layout, received, sizeof(received)) == SNAPSHOT_OK);
}

static void test_start(test_link_t *link, snapshot_layout_t layout, uint32_t loss_seed)
{
    net_loop_config_t cfg = {.seed = loss_seed, .delay_ms = LINK_MS};
    if (loss_seed != 0) {
        cfg.loss = NET_RATE_SCALE / 10;
        cfg.jitter_ms = JITTER_MS;
    }
    CHECK(net_loop_create(link->pair, &cfg) == NET_OK);
    for (size_t i = 0; i < ENDPOINTS; i++) {
        net_event_t event = {0};
        CHECK(net_poll(link->pair[i], &event) == NET_OK && event.kind == NET_CONNECTED);
        link->peers[i] = event.peer;
    }
    test_reset(layout);
}

static void test_transfer(test_link_t *link, net_event_t *event, size_t size)
{
    CHECK(net_send(link->pair[0], link->peers[0], wire, size) == NET_OK);
    CHECK(net_loop_advance(link->pair[0], LINK_MS) == NET_OK);
    CHECK(net_poll(link->pair[1], event) == NET_OK && event->kind == NET_DATAGRAM);
    CHECK(event->size == size && !memcmp(wire, event->bytes, size));
}

static void test_stop(test_link_t *link)
{
    net_destroy(link->pair[0]);
    net_destroy(link->pair[1]);
}

static replica_queue_t test_queue(replica_item_t *items, size_t count)
{
    return (replica_queue_t){
        .schema = &MINOR, .items = items, .count = count,
        .scratch = scratch, .capacity = sizeof(scratch)
    };
}

static replica_status_t test_write(size_t *size, replica_queue_t *queue,
                                   snapshot_tick_t stamp, size_t limit)
{
    CHECK(limit <= sizeof(wire));
    snapshot_output_t output = {.bytes = wire, .capacity = limit, .written = size};
    return replica_send(&sender, output, queue, stamp);
}

static size_t test_emit(replica_queue_t *queue, uint32_t tick, const uint32_t *ack, size_t limit)
{
    size_t bytes = 0;
    snapshot_tick_t stamp = {.tick = tick, .ack = ack};
    CHECK(test_write(&bytes, queue, stamp, limit) == REPLICA_OK);
    CHECK(bytes > SNAPSHOT_HEADER_BYTES && bytes <= limit);
    return bytes;
}

static replica_status_t test_receive(const uint8_t *data, size_t size)
{
    snapshot_scratch_t work = {.bytes = scratch, .capacity = sizeof(scratch)};
    snapshot_view_t frame = {.bytes = data, .size = size};
    return replica_receive(&receiver, work, &MINOR, frame);
}

static void test_minor(uint32_t *id, replica_op_t *op, minor_t *copy, const uint8_t *row)
{
    replica_output_t output = {.id = id, .op = op, .object = copy};
    snapshot_view_t record = {.bytes = row, .size = MINOR_STRIDE};
    CHECK(replica_read(&MINOR, output, record) == REPLICA_OK);
}

static replica_receipt_t test_receipt(const replica_queue_t *queue, const uint32_t *ack)
{
    replica_receipt_t receipt = {0};
    CHECK(replica_receipt(queue, &receipt, ack) == REPLICA_OK);
    return receipt;
}

static void test_deliver(test_events_t *events, replica_op_t op)
{
    replica_op_t event = REPLICA_SKIP;
    CHECK(replica_deliver(&events->exists, &event, op) == REPLICA_OK);
    events->spawns += event == REPLICA_SPAWN;
    events->leaves += event == REPLICA_DESPAWN;
}

static bool test_selected(void *context, uint32_t id, bool visible)
{
    (void)visible;
    return id == *(uint32_t *)context;
}

static void test_identity(void)
{
    replica_binding_t local[2] = {0};
    replica_binding_t remote[2] = {0};
    replica_binding_t a = {.id = 7, .type = 4, .local = {.slot = 4, .generation = 16}};
    replica_binding_t b = {.id = 7, .type = 4, .local = {.slot = 19, .generation = 2}};
    CHECK(replica_bind(local, 2, 0, a) == REPLICA_OK);
    CHECK(replica_bind(remote, 2, 0, b) == REPLICA_OK);
    CHECK(replica_lookup(local, 2, 7)->local.slot == a.local.slot);
    CHECK(replica_lookup(remote, 2, 7)->local.slot == b.local.slot);
    CHECK(replica_bind(local, 2, 1, b) == REPLICA_ERR_ID);
    a.id = 8;
    CHECK(replica_bind(local, 2, 1, a) == REPLICA_ERR_ID);
    CHECK(replica_retire(local, 2, UINT32_MAX, 7) == REPLICA_OK);
    CHECK(replica_lookup(local, 2, 7) == NULL);
    CHECK(replica_bind(local, 2, SNAPSHOT_HISTORY - 2, b) == REPLICA_ERR_ID);
    CHECK(replica_bind(local, 2, SNAPSHOT_HISTORY - 1, b) == REPLICA_OK);
}

static void test_policy(void)
{
    static const replica_policy_t policy = {.includes = test_selected};
    uint32_t filter = 7;
    replica_view_t view = {.policy = &policy, .context = &filter};
    replica_item_t first = {.id = 7};
    replica_item_t second = {.id = 7};
    CHECK(replica_interest(&view, &first, vec_zero()) == REPLICA_OK);
    CHECK(first.op == REPLICA_SPAWN && first.visible);
    filter = 8;
    CHECK(replica_interest(&view, &second, vec_zero()) == REPLICA_OK);
    CHECK(second.op == REPLICA_SKIP && !second.visible && first.visible);
    CHECK(replica_interest(&view, &first, vec_zero()) == REPLICA_OK);
    CHECK(first.op == REPLICA_DESPAWN && !first.visible);
}

static void test_transition(test_events_t *events, const replica_item_t *item,
                            const uint8_t *row, uint32_t tick)
{
    replica_op_t op = REPLICA_SKIP;
    uint32_t id = 0;
    minor_t copy = {0};
    test_minor(&id, &op, &copy, row);
    CHECK(id == (op == REPLICA_SKIP ? 0 : item->id));
    if (tick == 1)
        CHECK(op == REPLICA_SPAWN);
    if (tick == 5)
        CHECK(op == REPLICA_DESPAWN);
    test_deliver(events, op);
    CHECK(events->exists == item->visible);
}

static void test_exchange(test_link_t *link, test_events_t *events, replica_queue_t *queue,
                          uint32_t tick)
{
    size_t size = test_emit(queue, tick, NULL, BUDGET);
    if (tick == 4)
        return;
    net_event_t event = {0};
    test_transfer(link, &event, size);
    CHECK(test_receive(event.bytes, event.size) == REPLICA_OK);
    test_transition(events, queue->items, snapshot_latest(&receiver, NULL), tick);
}

static void test_interest(void)
{
    static const float distances[] = {9, 10.1f, 9.9f, 11.9f, 12.1f, 11.9f, 10.1f, 10, 11};
    test_link_t link = {0};
    test_start(&link, test_layout(&MINOR, BUDGET, 1), 0);
    minor_t object = {.amount = 3};
    replica_item_t item = {.id = 17, .object = &object};
    replica_queue_t queue = test_queue(&item, 1);
    test_events_t events = {0};
    for (uint32_t i = 0; i < sizeof(distances) / sizeof(distances[0]); i++) {
        uint32_t ack = i - 1;
        const uint32_t *reply = i == 0 || i == 1 || i == 5 ? NULL : &ack;
        replica_receipt_t receipt = test_receipt(&queue, reply);
        vec3_t position = vec_make(distances[i], 0, 0);
        CHECK(replica_watch(&item, &RANGE, position, receipt) == REPLICA_OK);
        test_exchange(&link, &events, &queue, i);
    }
    CHECK(events.spawns == 2 && events.leaves == 1 && events.exists);
    puts("PASS interest, one initial spawn, one leave, one return");
    test_stop(&link);
}

static void test_pending(replica_op_t op, uint32_t index)
{
    if (index == 4 || index == 19)
        CHECK(op == REPLICA_SPAWN);
    if (index == 5 || index == 21)
        CHECK(op == REPLICA_UPDATE);
    if (index >= 7 && index < 11)
        CHECK(op == REPLICA_DESPAWN);
    if (index >= 11 && index < 16)
        CHECK(op == REPLICA_SKIP);
}

static uint32_t test_single(test_events_t *events, replica_queue_t *queue,
                            uint32_t tick, const uint32_t *ack)
{
    size_t bytes = test_emit(queue, tick, ack, ONE_RECORD);
    const replica_item_t *items = queue->items;
    CHECK(bytes == ONE_RECORD && items[0].skipped <= 1 && items[1].skipped <= 1);
    CHECK(test_receive(wire, bytes) == REPLICA_OK);
    uint32_t decoded = 0;
    const uint8_t *row = snapshot_latest(&receiver, &decoded);
    CHECK(row != NULL && decoded == tick);
    uint32_t id = 0;
    replica_op_t op = REPLICA_SKIP;
    minor_t copy = {0};
    test_minor(&id, &op, &copy, row);
    if (id == items[0].id)
        test_deliver(events, op);
    else
        CHECK(id == items[1].id && op == REPLICA_UPDATE);
    return decoded;
}

static void test_slow_ack(void)
{
    test_reset(test_layout(&MINOR, ONE_RECORD, 2));
    minor_t object = {.amount = 1};
    replica_item_t items[] = {
        {.id = 17, .object = &object},
        {.id = 18, .object = &object, .op = REPLICA_UPDATE}
    };
    replica_queue_t queue = test_queue(items, 2);
    uint32_t decoded[SLOW_SENDS] = {0};
    test_events_t events = {0};
    for (uint32_t i = 0; i < SLOW_SENDS; i++) {
        uint32_t tick = (i - 4u) * SEND_INTERVAL;
        const uint32_t *ack = i > FEEDBACK_LAG ? &decoded[i - FEEDBACK_LAG] : NULL;
        bool outside = (i >= 7 && i < 16) || i == 17;
        vec3_t position = vec_make(outside ? 13.0f : 9.0f, 0, 0);
        replica_receipt_t receipt = test_receipt(&queue, ack);
        CHECK(replica_watch(items, &RANGE, position, receipt) == REPLICA_OK);
        test_pending(items[0].op, i);
        decoded[i] = test_single(&events, &queue, tick, ack);
    }
    CHECK(events.spawns == 2 && events.leaves == 1 && events.exists);
    puts("PASS 48-tick feedback, one-slot churn, dropped ack and wrap");
}

static replica_op_t test_watch(replica_item_t *item, const replica_queue_t *queue,
                               vec3_t position, const uint32_t *ack)
{
    replica_receipt_t receipt = test_receipt(queue, ack);
    CHECK(replica_watch(item, &UNIT, position, receipt) == REPLICA_OK);
    return item->op;
}

static void test_event_period(void)
{
    enum { SENDS = 3 };
    static const struct {
        uint32_t ticks[SENDS];
        uint32_t absent;
        uint32_t accepted;
    } cases[] = {
        {.ticks = {UINT32_MAX - 59, UINT32_MAX - 19, 20}, .absent = 0,
         .accepted = UINT32_MAX - 19},
        {.ticks = {0, 40, 120}, .absent = 80, .accepted = 120},
        {.ticks = {UINT32_MAX - 21, 11, 45}, .absent = 12, .accepted = 11},
        {.ticks = {0, INT32_MAX, UINT32_MAX - 1}, .absent = 0, .accepted = INT32_MAX}
    };
    vec3_t outside = vec_make(2, 0, 0);
    for (size_t n = 0; n < sizeof(cases) / sizeof(cases[0]); n++) {
        test_reset(test_layout(&MINOR, ONE_RECORD, 1));
        replica_item_t item = {.id = 1, .visible = true};
        replica_queue_t queue = test_queue(&item, 1);
        for (size_t i = 0; i < SENDS; i++) {
            CHECK(test_watch(&item, &queue, outside, NULL) == REPLICA_DESPAWN);
            test_emit(&queue, cases[n].ticks[i], NULL, ONE_RECORD);
        }
        CHECK(test_watch(&item, &queue, outside, &cases[n].absent) == REPLICA_DESPAWN);
        CHECK(test_watch(&item, &queue, outside, &cases[n].accepted) == REPLICA_SKIP);
    }
}

static void test_overflow(replica_queue_t *queue, uint32_t tick, const uint32_t *ack)
{
    size_t bytes = 0;
    snapshot_tick_t stamp = {.tick = tick};
    CHECK(test_write(&bytes, queue, stamp, ONE_RECORD - 1) == REPLICA_ERR_SPACE);
    replica_item_t copy = queue->items[0];
    CHECK(test_watch(&copy, queue, vec_make(2, 0, 0), ack) == REPLICA_SKIP);
}

static void test_event_window(void)
{
    static const uint32_t gaps[] = {16, 17, 17};
    vec3_t outside = vec_make(2, 0, 0);
    minor_t object = {0};
    replica_item_t items[] = {
        {.id = 1, .object = &object, .visible = true},
        {.id = 2, .object = &object, .visible = true, .op = REPLICA_UPDATE}
    };
    replica_queue_t queue = test_queue(items, 2);
    test_reset(test_layout(&MINOR, ONE_RECORD, queue.count));
    uint32_t ticks[REPLICA_SEND_HISTORY + 1] = {0};
    uint32_t tick = UINT32_MAX - 87;
    for (size_t i = 0; i <= REPLICA_SEND_HISTORY; i++) {
        ticks[i] = tick;
        CHECK(test_watch(items, &queue, outside, NULL) == REPLICA_DESPAWN);
        test_emit(&queue, tick, NULL, ONE_RECORD);
        CHECK(wire[SNAPSHOT_HEADER_BYTES] == (i % 2 ? REPLICA_UPDATE : REPLICA_DESPAWN));
        tick += gaps[i % (sizeof(gaps) / sizeof(gaps[0]))];
        if (i + 1 == REPLICA_SEND_HISTORY)
            test_overflow(&queue, tick, ticks);
    }
    replica_item_t delayed = items[0];
    CHECK(test_watch(&delayed, &queue, outside, ticks) == REPLICA_SKIP);
    CHECK(!test_receipt(&queue, ticks).bit);
    CHECK(test_watch(items, &queue, outside, ticks + 1) == REPLICA_DESPAWN);
    CHECK(test_watch(items, &queue, outside, ticks + 2) == REPLICA_SKIP);
    CHECK(test_watch(items, &queue, vec_zero(), ticks + 4) == REPLICA_SPAWN);
    test_emit(&queue, tick, NULL, ONE_RECORD);
    CHECK(test_watch(items, &queue, vec_zero(), ticks + 4) == REPLICA_SPAWN);
    puts("PASS sparse lifecycle window, exact id, failed send and superseded event");
}

static void test_event_run(void)
{
    enum { PERIOD = 40, EXTRA = 3 };
    vec3_t outside = vec_make(2, 0, 0);
    replica_item_t item = {.id = 1, .visible = true};
    replica_queue_t queue = test_queue(&item, 1);
    test_reset(test_layout(&MINOR, ONE_RECORD, 1));
    for (uint32_t i = 0; i < REPLICA_SEND_HISTORY + EXTRA; i++) {
        CHECK(test_watch(&item, &queue, outside, NULL) == REPLICA_DESPAWN);
        test_emit(&queue, i * PERIOD, NULL, ONE_RECORD);
    }
    uint32_t ack = PERIOD + 1;
    CHECK(test_watch(&item, &queue, outside, &ack) == REPLICA_DESPAWN);
    ack = PERIOD;
    CHECK(!test_receipt(&queue, &ack).bit);
    CHECK(test_watch(&item, &queue, outside, &ack) == REPLICA_SKIP);
}

static void test_event_alias(void)
{
    enum { ITEMS = REPLICA_SEND_HISTORY + 4 };
    static const uint32_t jump[] = {0, 0x60000000, 0xc0000000};
    vec3_t outside = vec_make(2, 0, 0);
    minor_t object = {0};
    replica_item_t items[ITEMS] = {0};
    for (uint32_t i = 0; i < ITEMS; i++) {
        items[i] = (replica_item_t){
            .id = i + 1, .object = &object, .op = REPLICA_UPDATE, .visible = true
        };
    }
    replica_queue_t queue = test_queue(items, ITEMS);
    test_reset(test_layout(&MINOR, ONE_RECORD, queue.count));
    for (uint32_t i = 0; i < ITEMS; i++) {
        uint32_t tick = i < 3 ? jump[i] : i - 3;
        CHECK(test_watch(items, &queue, outside, NULL) == REPLICA_DESPAWN);
        test_emit(&queue, tick, NULL, ONE_RECORD);
        CHECK(wire[SNAPSHOT_HEADER_BYTES + 1] == i + 1);
        if (i == 3 || i + 1 == ITEMS)
            CHECK(test_watch(items, &queue, outside, jump) == REPLICA_DESPAWN);
    }
}

static void test_priority(void)
{
    static const uint32_t waits[] = {1, UINT32_MAX, UINT32_MAX, UINT32_MAX, 0, 5, 1, 0};
    static const uint32_t order[] = {2, 4, 6, 1, 7, 5};
    enum {
        ITEMS = sizeof(waits) / sizeof(waits[0]),
        SLOTS = sizeof(order) / sizeof(order[0]),
        LIMIT = SNAPSHOT_HEADER_BYTES + SLOTS * MINOR_STRIDE
    };
    minor_t object = {0};
    replica_item_t items[ITEMS] = {0};
    for (uint32_t i = 0; i < ITEMS; i++) {
        items[i] = (replica_item_t){
            .id = i + 1, .op = REPLICA_UPDATE, .object = &object, .skipped = waits[i]
        };
    }
    items[2].op = REPLICA_SKIP;
    replica_queue_t queue = test_queue(items, ITEMS);
    test_reset(test_layout(&MINOR, LIMIT, ITEMS));
    CHECK(test_emit(&queue, 1, NULL, LIMIT) == LIMIT);
    const uint8_t *data = snapshot_latest(&sender, NULL);
    CHECK(data != NULL);
    for (size_t i = 0; i < SLOTS; i++) {
        minor_t copy = {0};
        uint32_t id = 0;
        replica_op_t op = REPLICA_SKIP;
        test_minor(&id, &op, &copy, data + i * MINOR_STRIDE);
        CHECK(id == order[i] && op == REPLICA_UPDATE && items[id - 1].skipped == 0);
    }
    CHECK(items[2].skipped == 0 && items[ITEMS - 1].skipped == 1);
}

static void test_refresh(test_budget_t *world, const uint8_t *row, uint32_t tick)
{
    minor_t copy = {.local_only = SENTINEL};
    uint32_t id = 0;
    replica_op_t op = REPLICA_SKIP;
    test_minor(&id, &op, &copy, row);
    CHECK(id > 0 && id <= WORLD_COUNT && op == REPLICA_UPDATE);
    size_t index = id - 1;
    CHECK(copy.local_only == SENTINEL && copy.flag == world->objects[index].flag);
    CHECK(fabsf(copy.amount - world->objects[index].amount) <= QUANTIZATION_LIMIT);
    CHECK(tick > world->latest[index] && tick - world->latest[index] <= world->bound);
    world->latest[index] = tick;
}

static void test_route_reset(void)
{
    memset(&traffic, 0, sizeof(traffic));
    for (size_t i = 0; i < ENDPOINTS; i++) {
        uint32_t rate = PACKET_ROUTED_BYTES * SENDS_PER_SECOND;
        CHECK(packet_budget_init(&traffic.budget[i], PACKET_ROUTED_BYTES, rate) == PACKET_OK);
    }
    packet_message_t raw = {.size = BUDGET};
    packet_ack_t none = {0};
    packet_stream_t measure = packet_measure();
    if (raw.size > sizeof(raw.data))
        CHECK(packet_frame(&measure, &raw, &none, SESSION) == PACKET_ERR_RANGE);
}

static void test_route(test_link_t *link, packet_message_t *message, packet_ack_t *feedback,
                       size_t from)
{
    uint8_t datagram[PACKET_ROUTED_BYTES] = {DATA_ROUTE};
    packet_stream_t measure = packet_measure();
    CHECK(packet_frame(&measure, message, feedback, SESSION) == PACKET_OK);
    packet_stream_t out = packet_writer(datagram + PACKET_ROUTE_BYTES, PACKET_BYTES);
    CHECK(packet_frame(&out, message, feedback, SESSION) == PACKET_OK);
    CHECK(out.position == measure.position && out.position % PACKET_BYTE_BITS == 0);
    size_t size = PACKET_ROUTE_BYTES + out.position / PACKET_BYTE_BITS;
    CHECK(size == (size_t)OVERHEAD + message->size && size <= sizeof(datagram));
    packet_budget_t *limit = &traffic.budget[from];
    CHECK(packet_budget_charge(limit, traffic.now_ms, size) == PACKET_OK);
    CHECK(net_send(link->pair[from], link->peers[from], datagram, size) == NET_OK);
    traffic.total[from] += size;
    traffic.now_ms += LINK_MS;
    CHECK(net_loop_advance(link->pair[from], LINK_MS) == NET_OK);
    net_event_t event = {0};
    CHECK(net_poll(link->pair[1 - from], &event) == NET_OK && event.kind == NET_DATAGRAM);
    CHECK(event.size == size && event.bytes[0] == DATA_ROUTE);
    packet_stream_t in = packet_reader(event.bytes + PACKET_ROUTE_BYTES,
                                       event.size - PACKET_ROUTE_BYTES);
    packet_message_t decoded = {0};
    packet_ack_t ack = {0};
    CHECK(packet_frame(&in, &decoded, &ack, SESSION) == PACKET_OK);
    CHECK(in.position == out.position && decoded.size == message->size);
    CHECK(memcmp(decoded.data, message->data, decoded.size) == 0);
    *message = decoded;
    *feedback = ack;
}

static void test_round_trip(test_link_t *link, size_t size, uint32_t tick)
{
    CHECK(size <= PACKET_PAYLOAD);
    uint16_t sequence = (uint16_t)(UINT16_MAX - FEEDBACK_LAG + tick);
    packet_message_t data = {.sequence = sequence, .size = (uint16_t)size};
    packet_ack_t none = {0};
    memcpy(data.data, wire, size);
    test_route(link, &data, &none, 0);
    CHECK(!none.valid && data.sequence == sequence);
    CHECK(test_receive(data.data, data.size) == REPLICA_OK);
    CHECK(receiver.latest == tick);
    CHECK(packet_record(&traffic.accepted, sequence));
    packet_message_t reply = {0};
    packet_ack_t receipt = traffic.accepted;
    test_route(link, &reply, &receipt, 1);
    CHECK(reply.size == 0 && packet_is_acked(&receipt, sequence));
}

static void test_total(size_t full, size_t sends)
{
    CHECK(traffic.total[0] == sends * (full + OVERHEAD));
    CHECK(traffic.total[1] == sends * OVERHEAD);
    printf("PASS %zu sends, %zu routed bytes each, %d per ack, %zu data, %zu return\n",
           sends, full + OVERHEAD, OVERHEAD, traffic.total[0], traffic.total[1]);
}

static void test_budget_step(test_budget_t *world, test_link_t *link,
                             replica_queue_t *queue, uint32_t tick)
{
    for (uint32_t i = 0; i < WORLD_COUNT; i++)
        world->objects[i].amount = (float)(i + tick) + 0.003f;
    const uint32_t *ack = world->ack == 0 ? NULL : &world->ack;
    size_t bytes = test_emit(queue, tick, ack, world->limit);
    if (bytes > world->maximum)
        world->maximum = bytes;
    if (world->routed) {
        test_round_trip(link, bytes, tick);
    } else {
        net_event_t event = {0};
        test_transfer(link, &event, bytes);
        CHECK(test_receive(event.bytes, event.size) == REPLICA_OK);
    }
    const uint8_t *data = snapshot_latest(&receiver, &world->ack);
    CHECK(data && world->ack == tick);
    for (size_t i = 0; i < receiver.layout.count; i++)
        test_refresh(world, data + i * MINOR_STRIDE, tick);
    for (size_t i = 0; i < WORLD_COUNT; i++)
        CHECK(tick - world->latest[i] < world->bound);
}

static void test_populate(replica_item_t *items, minor_t *objects, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        objects[i].amount = (float)i;
        objects[i].flag = (uint8_t)(i & 1u);
        items[i] = (replica_item_t){.id = i + 1, .op = REPLICA_UPDATE, .object = &objects[i]};
    }
}

static void test_budget(size_t budget, bool routed)
{
    memset(&crowd, 0, sizeof(crowd));
    test_populate(crowd.items, crowd.objects, WORLD_COUNT);
    replica_queue_t queue = test_queue(crowd.items, WORLD_COUNT);
    const size_t per_send = (budget - SNAPSHOT_HEADER_BYTES) / MINOR_STRIDE;
    const size_t full = SNAPSHOT_HEADER_BYTES + per_send * MINOR_STRIDE;
    crowd.bound = (WORLD_COUNT + per_send - 1) / per_send;
    crowd.limit = budget;
    crowd.routed = routed;
    if (routed)
        test_route_reset();
    snapshot_layout_t layout = test_layout(&MINOR, budget, WORLD_COUNT);
    CHECK(layout.count == per_send && layout.stride == MINOR_STRIDE);
    test_link_t link = {0};
    test_start(&link, layout, 0);
    size_t bytes = 0;
    snapshot_tick_t stamp = {.tick = 1};
    CHECK(test_write(&bytes, &queue, stamp, full - 1) == REPLICA_ERR_SPACE);
    CHECK(crowd.items[WORLD_COUNT - 1].skipped == 0 && snapshot_latest(&sender, NULL) == NULL);
    for (uint32_t tick = 1; tick <= REFRESH_CYCLES * crowd.bound; tick++)
        test_budget_step(&crowd, &link, &queue, tick);
    CHECK(crowd.maximum == full);
    if (routed)
        test_total(full, REFRESH_CYCLES * crowd.bound);
    printf("PASS %d entities, %zu per send, max %zu of %zu bytes, refreshed within %zu sends\n",
           WORLD_COUNT, per_send, crowd.maximum, budget, crowd.bound);
    test_stop(&link);
}

static void test_prefixes(const uint8_t *data, size_t size)
{
    uint8_t metadata[sizeof(receiver)] = {0};
    uint8_t copy[NET_DATAGRAM_BYTES] = {0};
    CHECK(size <= sizeof(copy));
    memcpy(metadata, &receiver, sizeof(metadata));
    memcpy(saved_history, received, sizeof(saved_history));
    static const size_t fields[] = {TYPE_OFFSET, COUNT_OFFSET};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        memcpy(copy, data, size);
        memset(copy + fields[i], 0xff, sizeof(uint16_t));
        CHECK(test_receive(copy, size) == REPLICA_ERR_FORMAT);
    }
    for (size_t length = 0; length < size; length++)
        CHECK(test_receive(data, length) == REPLICA_ERR_FORMAT);
    CHECK(memcmp(metadata, &receiver, sizeof(metadata)) == 0);
    CHECK(memcmp(saved_history, received, sizeof(saved_history)) == 0);
}

static uint8_t test_verify_sparse(const minor_t *objects, uint32_t tick)
{
    uint32_t latest = 0;
    const uint8_t *frame = snapshot_latest(&receiver, &latest);
    CHECK(frame && latest == tick && latest <= UINT8_MAX);
    for (uint32_t i = 0; i < SPARSE_COUNT; i++) {
        minor_t copy = {0};
        replica_op_t op = REPLICA_SKIP;
        uint32_t id = 0;
        test_minor(&id, &op, &copy, frame + i * MINOR_STRIDE);
        CHECK(op == REPLICA_UPDATE && id == i + 1);
        CHECK(fabsf(copy.amount - objects[i].amount) < QUANTIZATION_LIMIT);
        CHECK(copy.flag == objects[i].flag);
    }
    return (uint8_t)latest;
}

static uint32_t test_feedback(test_link_t *link, const net_event_t *event,
                              const minor_t *objects, uint32_t tick)
{
    if (tick == 1 || tick == 3)
        test_prefixes(event->bytes, event->size);
    if (tick == RESTART - 1) {
        snapshot_layout_t layout = receiver.layout;
        CHECK(snapshot_init(&receiver, layout, received, sizeof(received)) == SNAPSHOT_OK);
    }
    replica_status_t result = test_receive(event->bytes, event->size);
    uint8_t feedback = 0;
    if (tick == RESTART - 1) {
        CHECK(result == REPLICA_ERR_BASE && snapshot_latest(&receiver, NULL) == NULL);
    } else {
        CHECK(result == REPLICA_OK);
        feedback = test_verify_sparse(objects, tick);
    }
    net_event_t reply = {0};
    CHECK(net_send(link->pair[1], link->peers[1], &feedback, sizeof(feedback)) == NET_OK);
    CHECK(net_loop_advance(link->pair[1], LINK_MS) == NET_OK);
    CHECK(net_poll(link->pair[0], &reply) == NET_OK && reply.kind == NET_DATAGRAM);
    CHECK(reply.size == 1);
    return reply.bytes[0];
}

static void test_sparse_emit(test_link_t *link, net_event_t *event,
                             replica_queue_t *queue, uint32_t tick)
{
    if (tick > 2)
        crowd.objects[SPARSE_COUNT - 1].amount += 1;
    const uint32_t *ack = crowd.ack ? &crowd.ack : NULL;
    size_t size = test_emit(queue, tick, ack, FULL);
    CHECK((size == FULL) == (tick == 1 || tick == RESTART || tick == RESUME));
    test_transfer(link, event, size);
}

static void test_sparse_link(void)
{
    snapshot_layout_t layout = test_layout(&MINOR, FULL, SPARSE_COUNT);
    CHECK(layout.count == SPARSE_COUNT && layout.stride == MINOR_STRIDE);
    test_link_t link = {0};
    test_start(&link, layout, 0);
    memset(&crowd, 0, sizeof(crowd));
    test_populate(crowd.items, crowd.objects, SPARSE_COUNT);
    replica_queue_t queue = test_queue(crowd.items, SPARSE_COUNT);
    size_t idle = 0;
    size_t sparse = 0;
    for (uint32_t tick = 1; tick <= RESUME + 1; tick++) {
        net_event_t event = {0};
        test_sparse_emit(&link, &event, &queue, tick);
        if (tick > RESTART && tick < RESUME)
            continue;
        if (tick == 2)
            idle = event.size;
        if (tick == 3)
            sparse = event.size;
        crowd.ack = test_feedback(&link, &event, crowd.objects, tick);
    }
    CHECK(idle < 32 && sparse * 20 < FULL && crowd.ack == RESUME + 1);
    printf("PASS 100 typed entities, full %d, idle %zu, one changed %zu, "
           "lost history and stalled client recovered\n", FULL, idle, sparse);
    test_stop(&link);
}

static void test_schema(void)
{
    replica_field_t invalid[] = {
        {.offset = 0, .kind = REPLICA_FLOAT, .extent = 1},
        {.offset = 1, .kind = REPLICA_FLAG, .extent = 1}
    };
    replica_schema_t bad = {
        .type = 7, .object_bytes = sizeof(minor_t), .fields = invalid, .count = 2
    };
    CHECK(replica_stride(&bad) == 0);
    invalid[1].offset = SIZE_MAX;
    CHECK(replica_stride(&bad) == 0);
    snapshot_layout_t layout = {.type = 11, .stride = 5, .count = 9};
    CHECK(replica_layout(&MINOR, &layout, SNAPSHOT_HEADER_BYTES, 2) == REPLICA_ERR_SPACE);
    CHECK(replica_layout(&MINOR, &layout, BUDGET, 0) == REPLICA_ERR_ARG);
    CHECK(replica_layout(&bad, &layout, BUDGET, 2) == REPLICA_ERR_ARG);
    CHECK(replica_layout(&MINOR, NULL, BUDGET, 2) == REPLICA_ERR_ARG);
    CHECK(layout.type == 11 && layout.count == 9 && layout.stride == 5);
}

static void test_invalid_view(void)
{
    static const replica_policy_t missing = {0};
    replica_item_t item = {.id = 5, .op = REPLICA_SPAWN, .visible = true, .events = 3};
    replica_view_t bad = {.enter_m = 2, .leave_m = 1};
    replica_receipt_t receipt = {.tick = 2};
    CHECK(replica_interest(&bad, &item, vec_zero()) == REPLICA_ERR_ARG);
    CHECK(replica_watch(&item, &bad, vec_zero(), receipt) == REPLICA_ERR_ARG);
    bad.policy = &missing;
    CHECK(replica_watch(&item, &bad, vec_zero(), receipt) == REPLICA_ERR_ARG);
    CHECK(replica_watch(&item, &UNIT, vec_make(NAN, 0, 0), receipt) == REPLICA_ERR_ARG);
    CHECK(replica_deliver(&item.visible, NULL, REPLICA_DESPAWN) == REPLICA_ERR_ARG);
    CHECK(replica_deliver(NULL, &item.op, REPLICA_UPDATE) == REPLICA_ERR_ARG);
    CHECK(item.visible && item.op == REPLICA_SPAWN && item.events == 3);
    replica_queue_t queue = test_queue(&item, 1);
    queue.next = REPLICA_SEND_HISTORY;
    CHECK(replica_receipt(&queue, &receipt, NULL) == REPLICA_ERR_ARG);
    CHECK(receipt.tick == 2);
    queue.next = 0;
    CHECK(replica_receipt(&queue, &receipt, NULL) == REPLICA_OK);
    CHECK(!receipt.valid && !receipt.tick && !receipt.bit);
}

static void test_collisions(void)
{
    test_reset(test_layout(&MINOR, BUDGET, 3));
    replica_item_t items[3] = {0};
    minor_t objects[3] = {0};
    test_populate(items, objects, 3);
    replica_queue_t queue = test_queue(items, 3);
    /* These ids all fold to one index. Compare the complete 32-bit value on a hit. */
    items[1].id = UINT32_C(0x100);
    items[2].id = items[1].id;
    size_t bytes = 33;
    snapshot_tick_t stamp = {.tick = 1};
    CHECK(test_write(&bytes, &queue, stamp, BUDGET) == REPLICA_ERR_ID);
    CHECK(bytes == 33 && !queue.retained && !snapshot_latest(&sender, NULL));
    items[2].id = UINT32_C(0x10000);
    bytes = test_emit(&queue, 1, NULL, BUDGET);
    size_t id = SNAPSHOT_HEADER_BYTES + MINOR_STRIDE + 1;
    memcpy(wire + id + MINOR_STRIDE, wire + id, sizeof(uint32_t));
    CHECK(test_receive(wire, bytes) == REPLICA_ERR_FORMAT);
    CHECK(!snapshot_latest(&receiver, NULL));
    const uint8_t *server = snapshot_latest(&sender, NULL);
    CHECK(server && bytes == SNAPSHOT_HEADER_BYTES + sender.state_bytes);
    memcpy(wire + SNAPSHOT_HEADER_BYTES, server, sender.state_bytes);
    CHECK(test_receive(wire, bytes) == REPLICA_OK);
    CHECK(memcmp(snapshot_latest(&receiver, NULL), server, sender.state_bytes) == 0);
    CHECK(test_receive(wire, bytes) == REPLICA_ERR_ORDER);
    puts("PASS distinct colliding ids and exact duplicate rejection");
}

static void test_atomic_read(const uint8_t *row)
{
    minor_t copy = {.local_only = SENTINEL, .amount = 99, .flag = 1};
    uint32_t id = 97;
    replica_op_t op = REPLICA_DESPAWN;
    replica_output_t output = {.id = &id, .op = &op, .object = &copy};
    uint8_t saved[sizeof(copy)] = {0};
    memcpy(saved, &copy, sizeof(saved));
    snapshot_view_t record = {.bytes = row, .size = MINOR_STRIDE};
    CHECK(replica_read(&MINOR, output, record) == REPLICA_ERR_VALUE);
    CHECK(id == 97 && op == REPLICA_DESPAWN && !memcmp(saved, &copy, sizeof(saved)));
    record.size--;
    CHECK(replica_read(&MINOR, output, record) == REPLICA_ERR_ARG);
    CHECK(id == 97 && op == REPLICA_DESPAWN && !memcmp(saved, &copy, sizeof(saved)));
}

static void test_bad_full(size_t size)
{
    const size_t second = SNAPSHOT_HEADER_BYTES + MINOR_STRIDE;
    const size_t offsets[] = {TYPE_OFFSET, COUNT_OFFSET, second, size - 1};
    memcpy(saved_history, received, sizeof(saved_history));
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        wire[offsets[i]] ^= 0x80;
        CHECK(test_receive(wire, size) == REPLICA_ERR_FORMAT);
        wire[offsets[i]] ^= 0x80;
    }
    wire[second + 1] = 1;
    CHECK(test_receive(wire, size) == REPLICA_ERR_FORMAT);
    CHECK(receiver.latest == 1 && memcmp(saved_history, received, sizeof(received)) == 0);
    wire[second + 1] = 2;
    CHECK(test_receive(wire, size) == REPLICA_OK);
}

static void test_rates(size_t size)
{
    snapshot_stats_t counters = {0};
    snapshot_view_t data = {.bytes = wire, .size = size};
    CHECK(snapshot_count(&counters, data, true, 3) == SNAPSHOT_OK);
    CHECK(snapshot_count(&counters, data, false, 3) == SNAPSHOT_OK);
    CHECK(counters.last_bytes == size && counters.baseline_age == 1 && counters.buffer_depth == 3);
    CHECK(snapshot_rates(&counters, 0) == SNAPSHOT_ERR_ARG);
    CHECK(snapshot_rates(&counters, 0.5) == SNAPSHOT_OK);
    CHECK(counters.sent_per_second == 46 && counters.received_per_second == 46);
    CHECK(counters.sent == 0 && counters.received == 0);
}

static void test_validation(void)
{
    test_reset(test_layout(&MINOR, BUDGET, 2));
    minor_t value = {.amount = NAN};
    replica_item_t items[2] = {
        {.id = 1, .op = REPLICA_UPDATE, .object = &value},
        {.id = 2, .op = REPLICA_UPDATE, .object = &value}
    };
    replica_queue_t queue = test_queue(items, 2);
    size_t size = 0;
    snapshot_tick_t stamp = {.tick = 1};
    CHECK(test_write(&size, &queue, stamp, BUDGET) == REPLICA_ERR_ARG);
    value.amount = 6;
    size = test_emit(&queue, 1, NULL, BUDGET);
    CHECK(test_receive(wire, size) == REPLICA_OK);
    value.amount = 11;
    test_bad_full(test_emit(&queue, 2, NULL, BUDGET));
    uint32_t ack = 2;
    minor_t changed = {.amount = 5};
    items[1].object = &changed;
    size = test_emit(&queue, 3, &ack, BUDGET);
    CHECK(size == SNAPSHOT_HEADER_BYTES + 1 + MINOR_STRIDE);
    memcpy(saved_history, received, sizeof(saved_history));
    wire[size - 1] = 2;
    test_atomic_read(wire + size - MINOR_STRIDE);
    CHECK(test_receive(wire, size) == REPLICA_ERR_FORMAT);
    CHECK(receiver.latest == 2 && memcmp(saved_history, received, sizeof(received)) == 0);
    wire[size - 1] = 0;
    CHECK(test_receive(wire, size) == REPLICA_OK);
    test_rates(size);
}

static void test_sample(void)
{
    replica_track_t track = {0};
    replica_playback_t config = {.ticks_per_second = 10, .extrapolation_ticks = 2};
    replica_pose_t pose = {.rotation = {.w = 1}, .velocity = {.x = 1}};
    replica_pose_t out = {0};
    CHECK(replica_sample(&track, &out, config, 10) == REPLICA_ERR_ORDER);
    CHECK(replica_push(&track, 10, &pose) == REPLICA_OK);
    CHECK(replica_push(&track, 10, &pose) == REPLICA_ERR_ORDER);
    pose.position.x = 2;
    pose.rotation = (quat_t){.imaginary = {.y = -1}, .w = -1};
    CHECK(replica_push(&track, 12, &pose) == REPLICA_OK);
    CHECK(replica_sample(&track, &out, config, 11) == REPLICA_OK);
    CHECK(out.position.x == 1 && fabsf(out.rotation.imaginary.y - 0.38268343f) < 0.0001f);
    pose.teleport = 1;
    pose.position.x = 10;
    CHECK(replica_push(&track, 14, &pose) == REPLICA_OK);
    CHECK(replica_sample(&track, &out, config, 13.99) == REPLICA_OK && out.position.x == 2);
    CHECK(replica_sample(&track, &out, config, 14) == REPLICA_OK && out.position.x == 10);
    CHECK(replica_sample(&track, &out, config, 15) == REPLICA_OK);
    CHECK(fabsf(out.position.x - 10.1f) < 0.001f);
    CHECK(replica_sample(&track, &out, config, 99) == REPLICA_OK);
    CHECK(fabsf(out.position.x - 10.2f) < 0.001f);
    config.ticks_per_second = 0;
    CHECK(replica_sample(&track, &out, config, 15) == REPLICA_ERR_ARG);
    CHECK(fabsf(out.position.x - 10.2f) < 0.001f);
}

static void test_converge(double round_trip)
{
    replica_clock_t clock = {0};
    CHECK(replica_observe(&clock, 100, round_trip) == REPLICA_OK);
    for (uint32_t i = 1; i <= 200; i++) {
        double before = clock.estimate;
        CHECK(replica_advance_clock(&clock, 1) == REPLICA_OK);
        if (i % 5 == 0)
            CHECK(replica_observe(&clock, 100 + i, 12) == REPLICA_OK);
        CHECK(clock.estimate > before && fabs(clock.estimate - before - 1) < 0.051);
    }
    CHECK(fabs(clock.estimate - 306) < 0.001);
}

static void test_clock(void)
{
    replica_clock_t clock = {0};
    CHECK(replica_advance_clock(&clock, 1) == REPLICA_ERR_ARG);
    CHECK(replica_observe(&clock, 1, -1) == REPLICA_ERR_ARG);
    CHECK(replica_observe(&clock, UINT32_MAX - 1, 0) == REPLICA_OK);
    CHECK(replica_observe(&clock, 1, 0) == REPLICA_OK);
    CHECK(clock.observed == (double)UINT32_MAX + 2);
    CHECK(replica_observe(&clock, UINT32_MAX, 0) == REPLICA_ERR_ORDER);
    test_converge(0);
    test_converge(24);
    puts("PASS monotonic clock, +/-6 tick initial bias below 0.001 tick after 200 ticks");
}

static void test_world(test_world_t *world, bool reverse)
{
    CHECK(scene_init(&world->scene) == SCENE_OK);
    memset(world->bindings, 0, sizeof(world->bindings));
    for (uint32_t i = 0; i < MOTION_COUNT; i++) {
        size_t node = 0;
        nn_ref_t ref = {0};
        uint32_t id = reverse ? MOTION_COUNT - i : i + 1;
        CHECK(scene_add(&world->scene, &node, NN_NONE) == SCENE_OK);
        CHECK(scene_capture_ref(&world->scene, &ref, node) == SCENE_OK);
        replica_binding_t binding = {.id = id, .type = REPLICA_POSE.type, .local = ref};
        CHECK(replica_bind(world->bindings, MOTION_COUNT, 0, binding) == REPLICA_OK);
    }
}

static size_t test_node(const test_world_t *world, uint32_t id)
{
    const replica_binding_t *binding = replica_lookup(world->bindings, MOTION_COUNT, id);
    size_t node = 0;
    CHECK(binding != NULL && binding->type == REPLICA_POSE.type);
    CHECK(scene_resolve_ref(&world->scene, &node, binding->local) == SCENE_OK);
    return node;
}

static double test_angle(quat_t a, quat_t b)
{
    double plus = hypot(vec_length(vec_add(a.imaginary, b.imaginary)), (double)a.w + b.w);
    double minus = hypot(vec_length(vec_sub(a.imaginary, b.imaginary)), (double)a.w - b.w);
    return 4 * atan2(fmin(plus, minus), fmax(plus, minus));
}

static void test_acks(test_client_t *client)
{
    net_event_t event = {0};
    for (size_t i = 0; i <= NET_LOOP_PACKETS; ++i) {
        net_status_t status = net_poll(client->link.pair[0], &event);
        if (status == NET_EMPTY)
            return;
        CHECK(status == NET_OK && event.kind == NET_DATAGRAM);
        CHECK(event.size == sizeof(uint16_t));
        uint32_t tick = snapshot_read16(event.bytes);
        if (tick > client->ack)
            client->ack = tick;
    }
    CHECK(false);
}

static void test_track(test_client_t *client, const uint8_t *row)
{
    replica_pose_t pose = {0};
    uint32_t id = 0;
    replica_op_t op = REPLICA_SKIP;
    replica_output_t output = {.id = &id, .op = &op, .object = &pose};
    snapshot_view_t record = {.bytes = row, .size = receiver.layout.stride};
    CHECK(replica_read(&REPLICA_POSE, output, record) == REPLICA_OK);
    CHECK(id > 0 && id <= MOTION_COUNT && op == REPLICA_UPDATE);
    replica_track_t *track = &client->tracks[id - 1];
    CHECK(replica_push(track, client->clock.observed, &pose) == REPLICA_OK);
}

static void test_observe(test_client_t *client, snapshot_view_t frame)
{
    uint32_t tick = 0;
    const uint8_t *records = snapshot_latest(&receiver, &tick);
    CHECK(records != NULL);
    CHECK(replica_observe(&client->clock, tick, client->lossy ? 14 : 4) == REPLICA_OK);
    for (size_t i = 0; i < MOTION_COUNT; i++)
        test_track(client, records + i * receiver.layout.stride);
    size_t depth = client->tracks[0].count;
    CHECK(snapshot_count(&client->stats, frame, false, depth) == SNAPSHOT_OK);
    CHECK(tick <= UINT16_MAX);
    uint8_t feedback[sizeof(uint16_t)] = {0};
    snapshot_write16(feedback, (uint16_t)tick);
    test_link_t *link = &client->link;
    CHECK(net_send(link->pair[1], link->peers[1], feedback, sizeof(feedback)) == NET_OK);
}

static void test_drain(test_client_t *client)
{
    if (client->clock.valid)
        CHECK(replica_advance_clock(&client->clock, 1) == REPLICA_OK);
    CHECK(net_loop_advance(client->link.pair[0], STEP_MS) == NET_OK);
    test_acks(client);
    snapshot_scratch_t work = {.bytes = scratch, .capacity = sizeof(scratch)};
    net_event_t event = {0};
    for (size_t i = 0; i <= NET_LOOP_PACKETS; ++i) {
        net_status_t status = net_poll(client->link.pair[1], &event);
        if (status == NET_EMPTY)
            return;
        CHECK(status == NET_OK && event.kind == NET_DATAGRAM);
        snapshot_view_t frame = {.bytes = event.bytes, .size = event.size};
        replica_status_t result = replica_receive(&receiver, work, &REPLICA_POSE, frame);
        if (result == REPLICA_ERR_ORDER)
            continue;
        CHECK(result == REPLICA_OK);
        test_observe(client, frame);
    }
    CHECK(false);
}

static void test_advance(test_world_t *server, replica_pose_t *poses, uint32_t tick)
{
    float seconds = (float)tick / (float)PLAYBACK.ticks_per_second;
    for (uint32_t i = 0; i < MOTION_COUNT; i++) {
        size_t node = test_node(server, i + 1);
        float speed = 1.71f + 0.35f * (float)i;
        poses[i].velocity = vec_make(speed, 0.173f, -0.433f * speed);
        vec3_t position = vec_scale(poses[i].velocity, seconds);
        vec3_t angles = vec_make(0.1f, seconds * speed, 0.3f);
        CHECK(scene_set_position(&server->scene, node, position) == SCENE_OK);
        CHECK(scene_set_euler(&server->scene, node, angles) == SCENE_OK);
    }
    scene_update(&server->scene);
    for (uint32_t i = 0; i < MOTION_COUNT; i++) {
        size_t node = test_node(server, i + 1);
        CHECK(scene_world_position(&server->scene, &poses[i].position, node) == SCENE_OK);
        poses[i].rotation = server->scene.nodes[node].rotation;
    }
}

static void test_publish(test_client_t *client, replica_queue_t *queue,
                         const replica_pose_t *poses, uint32_t tick)
{
    for (uint32_t i = 0; i < MOTION_COUNT; i++) {
        uint32_t row = (i + tick / 2) % MOTION_COUNT;
        queue->items[row] = (replica_item_t){
            .id = i + 1, .op = REPLICA_UPDATE, .object = &poses[i]
        };
    }
    const uint32_t *ack = client->ack ? &client->ack : NULL;
    size_t bytes = test_emit(queue, tick, ack, sizeof(wire));
    snapshot_view_t frame = {.bytes = wire, .size = bytes};
    size_t depth = client->tracks[0].count;
    CHECK(snapshot_count(&client->stats, frame, true, depth) == SNAPSHOT_OK);
    test_link_t *link = &client->link;
    CHECK(net_send(link->pair[0], link->peers[0], wire, bytes) == NET_OK);
}

static void test_present(test_world_t *world, const test_client_t *client,
                         const replica_pose_t *expected)
{
    CHECK(scene_snapshot(&world->scene) == SCENE_OK);
    double now = client->clock.estimate;
    for (uint32_t i = 0; i < MOTION_COUNT; i++) {
        replica_pose_t shown = {0};
        CHECK(replica_sample(&client->tracks[i], &shown, PLAYBACK, now) == REPLICA_OK);
        CHECK(vec_near(shown.velocity, expected[i].velocity, QUANTIZATION_LIMIT));
        size_t node = test_node(world, i + 1);
        CHECK(scene_set_position_immediate(&world->scene, node, shown.position) == SCENE_OK);
        CHECK(scene_set_rotation_immediate(&world->scene, node, shown.rotation) == SCENE_OK);
    }
}

static void test_step(test_motion_t *motion, size_t i, vec3_t shown, quat_t rotation)
{
    CHECK(shown.x > motion->last[i].x);
    float step = vec_length(vec_sub(shown, motion->last[i]));
    double turn = test_angle(rotation, motion->rotation[i]);
    CHECK(turn > 0 && turn < 0.04);
    motion->turn = fmax(motion->turn, turn);
    motion->minimum = fminf(motion->minimum, step);
    motion->maximum = fmaxf(motion->maximum, step);
}

static void test_error(test_motion_t *motion, const replica_pose_t *expected,
                       vec3_t shown, quat_t rotation)
{
    vec3_t error = vec_sub(shown, expected->position);
    double axis = fmax(fabs(error.x), fmax(fabs(error.y), fabs(error.z)));
    motion->error = fmax(motion->error, axis);
    motion->angle = fmax(motion->angle, test_angle(rotation, expected->rotation));
}

static void test_compare(test_motion_t *motion, const test_world_t *world,
                         const replica_pose_t *expected, uint32_t tick)
{
    CHECK(scene_interpolate(&world->scene, &presentation, 0.37f) == SCENE_OK);
    for (uint32_t i = 0; i < MOTION_COUNT; i++) {
        size_t node = test_node(world, i + 1);
        vec3_t shown = vec_zero();
        CHECK(scene_world_position(&presentation, &shown, node) == SCENE_OK);
        quat_t rotation = presentation.nodes[node].rotation;
        test_error(motion, &expected[i], shown, rotation);
        if (tick > WARM_UP)
            test_step(motion, i, shown, rotation);
        motion->last[i] = shown;
        motion->rotation[i] = rotation;
    }
}

static void test_report(test_client_t *client, const test_motion_t *motion, uint32_t seed)
{
    CHECK(motion->minimum > 0 && motion->maximum < 0.05f);
    if (!client->lossy) {
        CHECK(motion->error < 0.0051 && motion->angle < 0.00007);
        printf("PASS delayed scenes, max per-axis %.7f m, angle %.8f rad\n",
               motion->error, motion->angle);
    }
    snapshot_stats_t *stats = &client->stats;
    const double duration = (double)MOTION_TICKS / PLAYBACK.ticks_per_second;
    CHECK(stats->buffer_depth == SNAPSHOT_HISTORY);
    CHECK(snapshot_rates(stats, duration) == SNAPSHOT_OK);
    CHECK(stats->sent_per_second > 0 && stats->received_per_second > 0);
    printf("PASS %s seed %" PRIu32 ", steps %.6f..%.6f m, max turn %.6f rad, "
           "max axis error %.6f m, %.0f B/s sent, %.0f accepted\n",
           client->lossy ? "lossy" : "clean", seed, motion->minimum, motion->maximum,
           motion->turn, motion->error, stats->sent_per_second, stats->received_per_second);
}

static void test_motion(uint32_t loss_seed)
{
    memset(&playback, 0, sizeof(playback));
    playback.lossy = loss_seed != 0;
    snapshot_layout_t layout = test_layout(&REPLICA_POSE, NET_DATAGRAM_BYTES, MOTION_COUNT);
    test_start(&playback.link, layout, loss_seed);
    test_world(&authoritative, false);
    test_world(&replicated, true);
    for (uint32_t i = 0; i < MOTION_COUNT; i++)
        CHECK(test_node(&authoritative, i + 1) != test_node(&replicated, i + 1));
    replica_item_t items[MOTION_COUNT] = {0};
    replica_queue_t queue = {
        .schema = &REPLICA_POSE, .items = items, .count = MOTION_COUNT,
        .scratch = scratch, .capacity = sizeof(scratch)
    };
    test_motion_t motion = {.minimum = 1};
    for (uint32_t tick = 1; tick <= MOTION_TICKS; tick++) {
        test_drain(&playback);
        replica_pose_t *poses = truth[tick % (DELAY_TICKS + 1)];
        test_advance(&authoritative, poses, tick);
        if (tick % 2 == 0)
            test_publish(&playback, &queue, poses, tick);
        if (tick < WARM_UP)
            continue;
        const replica_pose_t *expected = truth[(tick - DELAY_TICKS) % (DELAY_TICKS + 1)];
        test_present(&replicated, &playback, expected);
        test_compare(&motion, &replicated, expected, tick);
    }
    test_report(&playback, &motion, loss_seed);
    test_stop(&playback.link);
}
