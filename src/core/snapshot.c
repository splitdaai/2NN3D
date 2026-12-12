/* Fixed-layout snapshots. A delta replaces whole slots in one acknowledged state. */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "nn3d/snapshot.h"
#include "snapshot_wire.h"

/* All multibyte header fields are little-endian. A full frame carries no change bitmap. */
enum {
    SNAP_FULL = 0,
    SNAP_DELTA = 1,
    SNAP_KIND = 0,
    SNAP_STRIDE = 1,
    SNAP_TYPE = 2,
    SNAP_COUNT = 4,
    SNAP_TICK = 6,
    SNAP_BASE = 10,
    SNAP_HALF_BITS = 16
};

/* A validated header names the baseline only for delta frames. */
typedef struct {
    uint32_t tick;
    uint32_t prior;
    snapshot_view_t body;
    bool delta;
} snapshot_header_t;

/* Reject duplicates, older frames and exactly half a wrap. */
static bool snapshot_is_forward(const snapshot_t *history, uint32_t tick);

/* Locate the caller-owned slot for one tick. */
static uint8_t *snapshot_slot(const snapshot_t *history, uint32_t tick);

/* Resolve a retained baseline strictly before this frame inside its window. */
static const uint8_t *snapshot_base(const snapshot_t *history, uint32_t tick, uint32_t base);

/* Choose the shorter payload size. A tie favors the full frame. */
static size_t snapshot_delta_size(snapshot_layout_t layout, snapshot_view_t state,
                                  const uint8_t *base);

/* Store the fixed fields in a frame whose capacity the caller has checked. */
static void snapshot_write_header(uint8_t *out, snapshot_layout_t layout, snapshot_header_t header);

/* Store replacements in slot order, one low-bit-first flag per replacement. */
static void snapshot_delta(uint8_t *mask, snapshot_layout_t layout,
                           const uint8_t *base, const uint8_t *state);

/* Retain a completed slot while expiring the old ones. */
static void snapshot_commit(snapshot_t *history, uint32_t tick);

/* Publish a frame only after validation succeeds. */
static snapshot_status_t snapshot_accept(snapshot_t *history, snapshot_scratch_t scratch,
                                         snapshot_view_t frame, snapshot_check_t check);

/* Round up the change bitmap to whole bytes. */
static size_t snapshot_mask_bytes(snapshot_layout_t layout);

/* Check the fixed fields against the negotiated layout. */
static snapshot_status_t snapshot_parse(const snapshot_t *history, snapshot_header_t *header,
                                        snapshot_view_t frame);

/* Reconstruct a delta without mutating the destination on rejection. */
static snapshot_status_t snapshot_expand(const snapshot_t *history, uint8_t *dst,
                                         const snapshot_header_t *header);

/* Check exact replacement count and all unused mask bits. */
static bool snapshot_is_delta(snapshot_layout_t layout, const uint8_t *mask, size_t size);

/* Reconstruct one validated change list against its retained baseline. */
static void snapshot_restore(uint8_t *dst, snapshot_layout_t layout, const uint8_t *mask,
                             const uint8_t *base);

size_t snapshot_storage_bytes(snapshot_layout_t layout)
{
    if (layout.stride == 0 || layout.count == 0 ||
        layout.count > SIZE_MAX / SNAPSHOT_HISTORY / layout.stride)
        return 0;
    return (size_t)layout.count * layout.stride * SNAPSHOT_HISTORY;
}

snapshot_status_t snapshot_init(snapshot_t *history, snapshot_layout_t layout,
                                uint8_t *storage, size_t capacity)
{
    size_t needed = snapshot_storage_bytes(layout);
    if (history == NULL || storage == NULL || needed == 0)
        return SNAPSHOT_ERR_ARG;
    if (capacity < needed)
        return SNAPSHOT_ERR_SPACE;
    *history = (snapshot_t){.layout = layout, .storage = storage,
                            .state_bytes = needed / SNAPSHOT_HISTORY};
    return SNAPSHOT_OK;
}

snapshot_status_t snapshot_encode(snapshot_t *history, snapshot_output_t output,
                                  snapshot_tick_t stamp, snapshot_view_t state)
{
    if (!history || !history->storage || !state.bytes || !output.bytes ||
        !output.written || state.size != history->state_bytes)
        return SNAPSHOT_ERR_ARG;
    if (!snapshot_is_forward(history, stamp.tick))
        return SNAPSHOT_ERR_ORDER;
    const uint8_t *base = NULL;
    if (stamp.ack)
        base = snapshot_base(history, stamp.tick, *stamp.ack);
    size_t body = base ? snapshot_delta_size(history->layout, state, base) : state.size;
    if (output.capacity < SNAPSHOT_HEADER_BYTES + body)
        return SNAPSHOT_ERR_SPACE;

    bool delta = body < state.size;
    snapshot_header_t header = {
        .tick = stamp.tick, .prior = delta ? *stamp.ack : 0, .delta = delta
    };
    snapshot_write_header(output.bytes, history->layout, header);
    uint8_t *payload = output.bytes + SNAPSHOT_HEADER_BYTES;
    if (delta && body == snapshot_mask_bytes(history->layout))
        memset(payload, 0, body);
    else if (delta)
        snapshot_delta(payload, history->layout, base, state.bytes);
    else
        memcpy(payload, state.bytes, body);
    memcpy(snapshot_slot(history, stamp.tick), state.bytes, state.size);
    snapshot_commit(history, stamp.tick);
    *output.written = SNAPSHOT_HEADER_BYTES + body;
    return SNAPSHOT_OK;
}

/* Raw decoding publishes directly only after the complete frame passes validation. */
snapshot_status_t snapshot_decode(snapshot_t *history, const uint8_t *data, size_t size)
{
    snapshot_view_t frame = {.bytes = data, .size = size};
    return snapshot_accept(history, (snapshot_scratch_t){0}, frame, (snapshot_check_t){0});
}

snapshot_status_t snapshot_decode_checked(snapshot_t *history, snapshot_scratch_t scratch,
                                          snapshot_view_t frame, snapshot_check_t check)
{
    const snapshot_policy_t *policy = check.policy;
    if (!policy || !policy->accept || !scratch.bytes)
        return SNAPSHOT_ERR_ARG;
    return snapshot_accept(history, scratch, frame, check);
}

const uint8_t *snapshot_latest(const snapshot_t *history, uint32_t *out_tick)
{
    if (history == NULL || history->present == 0)
        return NULL;
    if (out_tick != NULL)
        *out_tick = history->latest;
    return snapshot_slot(history, history->latest);
}

snapshot_status_t snapshot_count(snapshot_stats_t *stats, snapshot_view_t frame,
                                 bool sending, size_t buffer_depth)
{
    if (!stats || !frame.bytes || frame.size < SNAPSHOT_HEADER_BYTES)
        return SNAPSHOT_ERR_ARG;
    if (frame.bytes[SNAP_KIND] > SNAP_DELTA)
        return SNAPSHOT_ERR_FORMAT;
    uint64_t *total = sending ? &stats->sent : &stats->received;
    if (frame.size > UINT64_MAX - *total)
        return SNAPSHOT_ERR_RANGE;
    *total += frame.size;
    stats->last_bytes = frame.size;
    stats->buffer_depth = buffer_depth;
    stats->baseline_age = frame.bytes[SNAP_KIND] == SNAP_FULL ? 0 :
        snapshot_read32(frame.bytes + SNAP_TICK) - snapshot_read32(frame.bytes + SNAP_BASE);
    return SNAPSHOT_OK;
}

snapshot_status_t snapshot_rates(snapshot_stats_t *stats, double seconds)
{
    if (stats == NULL || !isfinite(seconds) || seconds <= 0)
        return SNAPSHOT_ERR_ARG;
    double sent = (double)stats->sent / seconds;
    double received = (double)stats->received / seconds;
    if (!isfinite(sent) || !isfinite(received))
        return SNAPSHOT_ERR_RANGE;
    stats->sent_per_second = sent;
    stats->received_per_second = received;
    stats->sent = 0;
    stats->received = 0;
    return SNAPSHOT_OK;
}

uint16_t snapshot_read16(const uint8_t *src)
{
    assert(src);
    return (uint16_t)(src[0] | (uint16_t)src[1] << CHAR_BIT);
}

uint32_t snapshot_read32(const uint8_t *src)
{
    assert(src);
    return snapshot_read16(src) | ((uint32_t)snapshot_read16(src + sizeof(uint16_t))
                                   << SNAP_HALF_BITS);
}

void snapshot_write16(uint8_t *dst, uint16_t value)
{
    assert(dst);
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> CHAR_BIT);
}

void snapshot_write32(uint8_t *dst, uint32_t value)
{
    assert(dst);
    snapshot_write16(dst, (uint16_t)value);
    snapshot_write16(dst + sizeof(uint16_t), (uint16_t)(value >> SNAP_HALF_BITS));
}

static bool snapshot_is_forward(const snapshot_t *history, uint32_t tick)
{
    assert(history);
    uint32_t distance = tick - history->latest;
    return history->present == 0 || (distance != 0 && distance <= INT32_MAX);
}

static uint8_t *snapshot_slot(const snapshot_t *history, uint32_t tick)
{
    assert(history && history->storage);
    assert(history->state_bytes);
    return history->storage + (tick % SNAPSHOT_HISTORY) * history->state_bytes;
}

static const uint8_t *snapshot_base(const snapshot_t *history, uint32_t tick, uint32_t base)
{
    assert(history && history->storage);
    uint32_t age = tick - base;
    uint32_t index = history->latest - base;
    if (age == 0 || age >= SNAPSHOT_HISTORY || index >= SNAPSHOT_HISTORY ||
        (history->present & (UINT32_C(1) << index)) == 0)
        return NULL;
    return snapshot_slot(history, base);
}

static size_t snapshot_delta_size(snapshot_layout_t layout, snapshot_view_t state,
                                  const uint8_t *base)
{
    assert(layout.stride && state.size == (size_t)layout.count * layout.stride);
    assert(base && state.bytes);
    size_t delta = snapshot_mask_bytes(layout);
    if (delta < state.size && !memcmp(base, state.bytes, state.size))
        return delta;
    for (size_t i = 0; i < state.size && delta < state.size; i += layout.stride) {
        if (memcmp(base + i, state.bytes + i, layout.stride))
            delta += layout.stride;
    }
    return delta < state.size ? delta : state.size;
}

static void snapshot_write_header(uint8_t *out, snapshot_layout_t layout, snapshot_header_t header)
{
    assert(out && layout.count && layout.stride);
    assert(header.delta || header.prior == 0);
    out[SNAP_KIND] = header.delta ? SNAP_DELTA : SNAP_FULL;
    out[SNAP_STRIDE] = layout.stride;
    snapshot_write16(out + SNAP_TYPE, layout.type);
    snapshot_write16(out + SNAP_COUNT, layout.count);
    snapshot_write32(out + SNAP_TICK, header.tick);
    snapshot_write32(out + SNAP_BASE, header.prior);
}

static void snapshot_delta(uint8_t *mask, snapshot_layout_t layout,
                           const uint8_t *base, const uint8_t *state)
{
    assert(mask && base && state);
    assert(layout.count && layout.stride);
    size_t bytes = snapshot_mask_bytes(layout);
    memset(mask, 0, bytes);
    uint8_t *next = mask + bytes;
    for (size_t i = 0; i < layout.count; i++) {
        size_t offset = i * layout.stride;
        if (memcmp(base + offset, state + offset, layout.stride) == 0)
            continue;
        mask[i / CHAR_BIT] |= (uint8_t)(1u << (i % CHAR_BIT));
        memcpy(next, state + offset, layout.stride);
        next += layout.stride;
    }
}

static void snapshot_commit(snapshot_t *history, uint32_t tick)
{
    assert(history && history->storage);
    assert(snapshot_is_forward(history, tick));
    uint32_t shift = tick - history->latest;
    history->present = shift < SNAPSHOT_HISTORY ? history->present << shift : 0;
    history->present |= 1;
    history->latest = tick;
}

static snapshot_status_t snapshot_accept(snapshot_t *history, snapshot_scratch_t scratch,
                                         snapshot_view_t frame, snapshot_check_t check)
{
    if (!history || !history->storage || !frame.bytes)
        return SNAPSHOT_ERR_ARG;
    const snapshot_policy_t *policy = check.policy;
    if (policy && scratch.capacity < history->state_bytes)
        return SNAPSHOT_ERR_SPACE;
    snapshot_header_t header = {0};
    snapshot_status_t status = snapshot_parse(history, &header, frame);
    if (status != SNAPSHOT_OK)
        return status;

    /* Full frames can be checked in the immutable datagram. Only a delta needs a
     * reconstruction buffer. Without a policy the final slot doubles as that buffer. */
    uint8_t *slot = snapshot_slot(history, header.tick);
    const uint8_t *state = header.body.bytes;
    if (header.delta) {
        uint8_t *work = policy ? scratch.bytes : slot;
        status = snapshot_expand(history, work, &header);
        if (status != SNAPSHOT_OK)
            return status;
        state = work;
    } else if (header.prior || header.body.size != history->state_bytes) {
        return SNAPSHOT_ERR_FORMAT;
    }
    if (policy && !policy->accept(state, history->layout, check.context))
        return SNAPSHOT_ERR_FORMAT;
    if (state != slot)
        memcpy(slot, state, history->state_bytes);
    snapshot_commit(history, header.tick);
    return SNAPSHOT_OK;
}

static size_t snapshot_mask_bytes(snapshot_layout_t layout)
{
    return ((size_t)layout.count + CHAR_BIT - 1) / CHAR_BIT;
}

static snapshot_status_t snapshot_parse(const snapshot_t *history, snapshot_header_t *header,
                                        snapshot_view_t frame)
{
    assert(history && header && frame.bytes);
    const uint8_t *data = frame.bytes;
    snapshot_layout_t layout = history->layout;
    if (frame.size < SNAPSHOT_HEADER_BYTES || data[SNAP_KIND] > SNAP_DELTA ||
        data[SNAP_STRIDE] != layout.stride || snapshot_read16(data + SNAP_TYPE) != layout.type ||
        snapshot_read16(data + SNAP_COUNT) != layout.count)
        return SNAPSHOT_ERR_FORMAT;
    uint32_t tick = snapshot_read32(data + SNAP_TICK);
    if (!snapshot_is_forward(history, tick))
        return SNAPSHOT_ERR_ORDER;
    *header = (snapshot_header_t){
        .tick = tick, .prior = snapshot_read32(data + SNAP_BASE),
        .body = {.bytes = data + SNAPSHOT_HEADER_BYTES, .size = frame.size - SNAPSHOT_HEADER_BYTES},
        .delta = data[SNAP_KIND] == SNAP_DELTA
    };
    return SNAPSHOT_OK;
}

static snapshot_status_t snapshot_expand(const snapshot_t *history, uint8_t *dst,
                                         const snapshot_header_t *header)
{
    assert(history && history->storage && dst);
    assert(header && header->delta && header->body.bytes);
    snapshot_view_t body = header->body;
    if (body.size >= history->state_bytes ||
        !snapshot_is_delta(history->layout, body.bytes, body.size))
        return SNAPSHOT_ERR_FORMAT;
    const uint8_t *base = snapshot_base(history, header->tick, header->prior);
    if (!base)
        return SNAPSHOT_ERR_BASE;
    snapshot_restore(dst, history->layout, body.bytes, base);
    return SNAPSHOT_OK;
}

static bool snapshot_is_delta(snapshot_layout_t layout, const uint8_t *mask, size_t size)
{
    size_t bytes = snapshot_mask_bytes(layout);
    if (size < bytes)
        return false;
    size_t tail = layout.count % CHAR_BIT;
    if (tail != 0 && (mask[bytes - 1] >> tail) != 0)
        return false;
    size_t expected = bytes;
    for (size_t i = 0; i < layout.count; i++) {
        if ((mask[i / CHAR_BIT] & (1u << (i % CHAR_BIT))) != 0)
            expected += layout.stride;
    }
    return expected == size;
}

static void snapshot_restore(uint8_t *dst, snapshot_layout_t layout, const uint8_t *mask,
                             const uint8_t *base)
{
    assert(dst && mask && base);
    assert(layout.count && layout.stride);
    memcpy(dst, base, (size_t)layout.count * layout.stride);
    const uint8_t *next = mask + snapshot_mask_bytes(layout);
    for (size_t i = 0; i < layout.count; i++) {
        uint8_t bit = (uint8_t)(1u << (i % CHAR_BIT));
        if (!(mask[i / CHAR_BIT] & bit))
            continue;
        memcpy(dst + i * layout.stride, next, layout.stride);
        next += layout.stride;
    }
}
