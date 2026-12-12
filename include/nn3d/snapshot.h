#ifndef NN_SNAPSHOT_H
#define NN_SNAPSHOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SNAPSHOT_HISTORY = 32, SNAPSHOT_HEADER_BYTES = 14 };

typedef enum {
    SNAPSHOT_OK = 0,
    SNAPSHOT_ERR_ARG,
    SNAPSHOT_ERR_SPACE,
    SNAPSHOT_ERR_FORMAT,
    SNAPSHOT_ERR_ORDER,
    SNAPSHOT_ERR_BASE,
    SNAPSHOT_ERR_RANGE
} snapshot_status_t;

/* Each slot has one fixed wire representation. Both endpoints agree on the type, entity
 * order and byte width. Supply canonical bytes, including any application quantization. */
typedef struct {
    uint16_t type;
    uint16_t count;
    uint8_t stride;
} snapshot_layout_t;

/* One history per peer and direction. Bit n represents latest minus n. A different
 * connection or layout needs a fresh history. The codec borrows storage until reset. */
typedef struct {
    snapshot_layout_t layout;
    uint8_t *storage;
    size_t state_bytes;
    uint32_t latest;
    uint32_t present;
} snapshot_t;

/* Borrow one immutable byte range for the duration of a call. */
typedef struct {
    const uint8_t *bytes;
    size_t size;
} snapshot_view_t;

/* Both outputs are required. No byte or length changes on failure. */
typedef struct {
    uint8_t *bytes;
    size_t capacity;
    size_t *written;
} snapshot_output_t;

/* Disjoint temporary space for one complete reconstructed state. */
typedef struct {
    uint8_t *bytes;
    size_t capacity;
} snapshot_scratch_t;

/* The acknowledgment names the last frame accepted by this peer. NULL forces a full frame. */
typedef struct {
    uint32_t tick;
    const uint32_t *ack;
} snapshot_tick_t;

/* Put a side-effect-free policy in a static const table. No frame pointers may escape. */
typedef struct {
    bool (*accept)(const uint8_t *state, snapshot_layout_t layout, const void *context);
} snapshot_policy_t;

/* Each call borrows its policy and optional application context. */
typedef struct {
    const snapshot_policy_t *policy;
    const void *context;
} snapshot_check_t;

/* One optional overlay sample per peer. Initialize to zero. */
typedef struct {
    uint64_t sent;
    uint64_t received;
    double sent_per_second;
    double received_per_second;
    size_t last_bytes;
    size_t buffer_depth;
    uint32_t baseline_age;
} snapshot_stats_t;

/* Return the caller storage requirement in bytes, or zero for an invalid layout. */
size_t snapshot_storage_bytes(snapshot_layout_t layout);

/* Borrow storage for the lifetime of the history. No allocation or teardown. */
snapshot_status_t snapshot_init(snapshot_t *history, snapshot_layout_t layout,
                                uint8_t *storage, size_t capacity);

/* Encode and retain the complete state. Advance by less than half a tick wrap per send.
 * Missing or unsuitable baselines, and deltas no smaller than a full frame, select
 * the full form. Maximum size is the header plus state_bytes. Failure leaves history
 * and outputs untouched. All ranges must be disjoint. */
snapshot_status_t snapshot_encode(snapshot_t *history, snapshot_output_t output,
                                  snapshot_tick_t stamp, snapshot_view_t state);

/* Apply one complete frame from a disjoint buffer. Rejection leaves history untouched.
 * On SNAPSHOT_ERR_BASE withhold acknowledgment to request a full frame. */
snapshot_status_t snapshot_decode(snapshot_t *history, const uint8_t *data, size_t size);

/* Stage the reconstructed state for validation before publishing. A policy rejection
 * returns SNAPSHOT_ERR_FORMAT. Scratch may change on failure. History may not. */
snapshot_status_t snapshot_decode_checked(snapshot_t *history, snapshot_scratch_t scratch,
                                          snapshot_view_t frame, snapshot_check_t check);

/* Borrow the latest complete state until the next successful update. Return NULL before
 * the first successful frame. Write its tick only if out_tick is non-NULL. */
const uint8_t *snapshot_latest(const snapshot_t *history, uint32_t *out_tick);

/* Count a successfully encoded or accepted frame. Full frames have zero baseline age. */
snapshot_status_t snapshot_count(snapshot_stats_t *stats, snapshot_view_t frame,
                                 bool sending, size_t buffer_depth);

/* Publish rates over a caller-timed interval. Invalid samples keep the previous totals. */
snapshot_status_t snapshot_rates(snapshot_stats_t *stats, double seconds);

#endif
