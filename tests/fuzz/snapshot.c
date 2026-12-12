/* Exercise the existing snapshot target through the same public byte views as the tests. */
#include <stdlib.h>
#include <string.h>

#include "nn3d/replica.h"

enum {
    RECORDS = 2,
    MAX_STATE = RECORDS * UINT8_MAX,
    MAX_FRAME = SNAPSHOT_HEADER_BYTES + MAX_STATE,
    MUTATION_BYTES = 2
};

/* Start at tick zero and require every rejection to preserve the complete history. */
static void fuzz_check(snapshot_view_t frame, snapshot_layout_t layout);

/* Verify the public row reader for each accepted frame. */
static void fuzz_rows(const snapshot_t *history);

/* Produce a complete frame or a delta, using the same state as the receiving end. */
static size_t fuzz_make(uint8_t *frame, snapshot_layout_t layout, bool full);

int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    snapshot_layout_t layout = {0};
    if (replica_layout(&REPLICA_POSE, &layout, MAX_FRAME, RECORDS) != REPLICA_OK)
        abort();
    fuzz_check((snapshot_view_t){.bytes = bytes, .size = size}, layout);
    uint8_t frame[MAX_FRAME] = {0};
    size_t length = fuzz_make(frame, layout, size && bytes[0] == 'F');
    for (size_t i = 1; i + 1 < size && i < MAX_FRAME * MUTATION_BYTES; i += MUTATION_BYTES)
        frame[bytes[i] % length] ^= bytes[i + 1];
    fuzz_check((snapshot_view_t){.bytes = frame, .size = length}, layout);
    return 0;
}

static size_t fuzz_make(uint8_t *frame, snapshot_layout_t layout, bool full)
{
    uint8_t ring[MAX_STATE * SNAPSHOT_HISTORY] = {0};
    uint8_t scratch[MAX_STATE] = {0};
    snapshot_t history = {0};
    if (snapshot_init(&history, layout, ring, sizeof(ring)) != SNAPSHOT_OK)
        abort();
    replica_pose_t pose = {.rotation = {.w = 1}};
    replica_item_t item = {.id = 1, .op = REPLICA_SKIP, .object = &pose};
    replica_queue_t queue = {
        .schema = &REPLICA_POSE, .items = &item, .count = 1,
        .scratch = scratch, .capacity = sizeof(scratch)
    };
    size_t length = 0;
    snapshot_output_t output = {.bytes = frame, .capacity = MAX_FRAME, .written = &length};
    if (replica_send(&history, output, &queue, (snapshot_tick_t){0}) != REPLICA_OK)
        abort();
    item.op = REPLICA_SPAWN;
    uint32_t tick = 0;
    snapshot_tick_t stamp = {.tick = 1, .ack = full ? NULL : &tick};
    if (replica_send(&history, output, &queue, stamp) != REPLICA_OK || !length)
        abort();
    return length;
}

static void fuzz_rows(const snapshot_t *history)
{
    const uint8_t *latest = snapshot_latest(history, NULL);
    size_t stride = history->layout.stride;
    for (size_t i = 0; i < history->layout.count; i++) {
        replica_pose_t copy = {0};
        replica_op_t op = REPLICA_SKIP;
        uint32_t id = 0;
        replica_output_t output = {.id = &id, .op = &op, .object = &copy};
        snapshot_view_t row = {.bytes = latest + i * stride, .size = stride};
        if (replica_read(&REPLICA_POSE, output, row) != REPLICA_OK)
            abort();
    }
}

static void fuzz_check(snapshot_view_t frame, snapshot_layout_t layout)
{
    uint8_t ring[MAX_STATE * SNAPSHOT_HISTORY] = {0};
    uint8_t scratch[MAX_STATE] = {0};
    uint8_t initial[MAX_FRAME] = {0};
    snapshot_t history = {0};
    if (snapshot_init(&history, layout, ring, sizeof(ring)) != SNAPSHOT_OK)
        abort();
    size_t written = 0;
    snapshot_output_t output = {.bytes = initial, .capacity = sizeof(initial), .written = &written};
    snapshot_view_t state = {.bytes = scratch, .size = history.state_bytes};
    if (snapshot_encode(&history, output, (snapshot_tick_t){0}, state) != SNAPSHOT_OK)
        abort();
    uint8_t metadata[sizeof(history)] = {0};
    memcpy(metadata, &history, sizeof(history));
    snapshot_scratch_t work = {.bytes = scratch, .capacity = sizeof(scratch)};
    if (replica_receive(&history, work, &REPLICA_POSE, frame) == REPLICA_OK) {
        fuzz_rows(&history);
        return;
    }
    if (memcmp(metadata, &history, sizeof(history)) != 0)
        abort();
    for (size_t i = 0; i < history.state_bytes * SNAPSHOT_HISTORY; i++) {
        if (ring[i] != 0)
            abort();
    }
}
