#ifndef NN_REPLICA_H
#define NN_REPLICA_H

#include "nn3d/id.h"
#include "nn3d/quat.h"
#include "nn3d/snapshot.h"

/* The prefix carries the operation and a little-endian network ID. */
enum {
    REPLICA_PREFIX = 1 + sizeof(uint32_t),
    REPLICA_FIELDS = 16,
    REPLICA_BATCH = 256,
    REPLICA_SEND_HISTORY = 64,
    REPLICA_CENTIMETRES_PER_M = 100
};

typedef enum {
    REPLICA_OK = 0,
    REPLICA_ERR_ARG,
    REPLICA_ERR_SPACE,
    REPLICA_ERR_ID,
    REPLICA_ERR_VALUE,
    REPLICA_ERR_FORMAT,
    REPLICA_ERR_ORDER,
    REPLICA_ERR_BASE,
    REPLICA_ERR_RANGE
} replica_status_t;

typedef enum { REPLICA_FLOAT, REPLICA_VEC3, REPLICA_QUAT, REPLICA_FLAG } replica_kind_t;
typedef enum { REPLICA_SKIP, REPLICA_SPAWN, REPLICA_UPDATE, REPLICA_DESPAWN } replica_op_t;

/* Offset names a float, vec3_t, quat_t or uint8_t in an application-owned object. Extent
 * specifies the symmetric range of each float/vector component. Rotations use unit range.
 * Flags must be 0 or 1. Local padding and undeclared fields never cross the wire. */
typedef struct {
    size_t offset;
    replica_kind_t kind;
    float extent;
} replica_field_t;

typedef struct {
    uint16_t type;
    size_t object_bytes;
    const replica_field_t *fields;
    size_t count;
} replica_schema_t;

typedef struct {
    vec3_t position;
    vec3_t velocity;
    quat_t rotation;
    uint8_t teleport;
} replica_pose_t;

/* One table per endpoint. Zero-initialize before binding nonzero IDs. */
typedef struct {
    nn_ref_t local;
    uint32_t id;
    uint32_t retired;
    uint16_t type;
    bool live;
} replica_binding_t;

/* An application can supply its own interest rule in a static const table. The
 * previous visibility supports hysteresis. A leave hides only this peer's instance. */
typedef struct {
    bool (*includes)(void *context, uint32_t id, bool visible);
} replica_policy_t;

typedef struct {
    vec3_t origin;
    float enter_m;
    float leave_m;
    const replica_policy_t *policy;
    void *context;
} replica_view_t;

/* Keep a zeroed item for each network ID per peer. Skipped eligible items gain priority
 * at each successful send. Only frames actually containing the event mark it sent. */
typedef struct {
    uint32_t id;
    replica_op_t op;
    const void *object;
    uint32_t skipped;
    bool visible;
    bool has_run;
    uint32_t first_event;
    uint32_t last_event;
    uint32_t event_period;
    uint64_t events;
} replica_item_t;

/* A zero receipt means no feedback. Apply only to the same queue before its next
 * successful send. Valid checks tick age. A zero bit can mean an unsent tick or
 * an older reply. Let replica_watch check delivery against the pending event. */
typedef struct {
    uint64_t bit;
    uint32_t tick;
    bool valid;
} replica_receipt_t;

/* Zero-initialize one queue per sending peer and stream. Keep pending items in the
 * queue even on sends where they do not fit. Reset the item when assigning a new ID.
 * Reset the queue, its items and the snapshot history together for a new session. */
typedef struct {
    const replica_schema_t *schema;
    replica_item_t *items;
    size_t count;
    uint8_t *scratch;
    size_t capacity;
    uint32_t ticks[REPLICA_SEND_HISTORY];
    uint32_t next;
    uint32_t retained;
} replica_queue_t;

/* The caller owns three disjoint destinations. Supply at least schema->object_bytes
 * writable bytes at object. A skip or despawn writes only id and op. */
typedef struct {
    uint32_t *id;
    replica_op_t *op;
    void *object;
} replica_output_t;

/* Fractional simulation ticks. Zero-initialize once per connection. Observe each
 * accepted frame once before pushing poses. Observed is the unwrapped frame tick.
 * Estimate advances each local step and never retreats. */
typedef struct {
    double observed;
    double estimate;
    double correction;
    uint32_t latest;
    bool valid;
} replica_clock_t;

typedef struct {
    replica_pose_t pose;
    double tick;
} replica_sample_t;

/* Keep a separate zeroed buffer for each visible entity. Reset it on spawn. */
typedef struct {
    replica_sample_t samples[SNAPSHOT_HISTORY];
    size_t next;
    size_t count;
} replica_track_t;

typedef struct {
    double ticks_per_second;
    double delay_ticks;
    double extrapolation_ticks;
} replica_playback_t;

/* Position and velocity range +/-327.67 in metres and metres per second. */
extern const replica_schema_t REPLICA_POSE;

/* Return zero for invalid, overlapping or oversized descriptions. */
size_t replica_stride(const replica_schema_t *schema);

/* Bind id, type and local. The table owns live and retired. Advances stay below half a wrap. */
replica_status_t replica_bind(replica_binding_t *table, size_t count, uint32_t tick,
                              replica_binding_t binding);

/* Quarantine a retired ID for SNAPSHOT_HISTORY ticks. */
replica_status_t replica_retire(replica_binding_t *table, size_t count, uint32_t tick, uint32_t id);

/* Return the current live binding, or NULL when absent. */
const replica_binding_t *replica_lookup(const replica_binding_t *table, size_t count, uint32_t id);

/* Recompute visibility and the immediate operation. For pending network events use watch. */
replica_status_t replica_interest(const replica_view_t *view, replica_item_t *item,
                                  vec3_t position);

/* Apply a decoded operation. Repeated spawns update an existing instance. Repeated despawns
 * and empty records produce REPLICA_SKIP. Keep one visibility flag per network ID. */
replica_status_t replica_deliver(bool *visible, replica_op_t *out, replica_op_t op);

/* Resolve feedback once per peer. Match the decoded tick to the last REPLICA_SEND_HISTORY
 * sends. Older replies can still match periodic runs. Outside both histories an event can
 * remain pending. NULL ack requests a zero receipt. Stay within half a tick wrap. */
replica_status_t replica_receipt(const replica_queue_t *queue, replica_receipt_t *out,
                                 const uint32_t *ack);

/* Refresh before each send. A transition stays pending until an acknowledgment for that
 * exact event or an opposite transition. An invalid view leaves the item intact. */
replica_status_t replica_watch(replica_item_t *item, const replica_view_t *view, vec3_t position,
                               replica_receipt_t receipt);

/* Use this layout on both ends. Keep a budget large enough for the header and one record. */
replica_status_t replica_layout(const replica_schema_t *schema, snapshot_layout_t *out,
                                size_t budget, size_t entities);

/* Send one frame on the caller's tick schedule. Pass the original acknowledgment for
 * baseline selection. Duplicate selected IDs return REPLICA_ERR_ID. The queue's
 * scratch space is temporary even on failure. */
replica_status_t replica_send(snapshot_t *history, snapshot_output_t output,
                              replica_queue_t *queue, snapshot_tick_t stamp);

/* Check all IDs, operations and fields before publishing. Borrow disjoint scratch space for
 * one complete snapshot. On REPLICA_ERR_BASE request a full frame by withholding the ack. */
replica_status_t replica_receive(snapshot_t *history, snapshot_scratch_t scratch,
                                 const replica_schema_t *schema, snapshot_view_t wire);

/* Decode one stride from snapshot_latest(). All outputs are unchanged on failure. */
replica_status_t replica_read(const replica_schema_t *schema, replica_output_t output,
                              snapshot_view_t record);

/* Incorporate a newly accepted frame. Round-trip time is measured in ticks. */
replica_status_t replica_observe(replica_clock_t *clock, uint32_t tick, double round_trip_ticks);

/* Smooth the estimate over the supplied nonnegative interval. */
replica_status_t replica_advance_clock(replica_clock_t *clock, double elapsed_ticks);

/* Reject stale, repeated or invalid samples. Normalize rotation on insertion. */
replica_status_t replica_push(replica_track_t *track, double observed, const replica_pose_t *pose);

/* Interpolate at estimate minus delay. Hold the oldest pose before the buffer and
 * extrapolate only to the configured duration after it. Never blend across a teleport. */
replica_status_t replica_sample(const replica_track_t *track, replica_pose_t *out,
                                replica_playback_t playback, double estimate);

#endif
