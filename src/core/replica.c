/* Canonical records, per-peer priority scheduling and local identity bindings. */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <string.h>

#include "nn3d/replica.h"
#include "snapshot_wire.h"

enum {
    REPLICA_HALF_ID_BITS = sizeof(uint16_t) * CHAR_BIT,
    REPLICA_VECTOR_COMPONENTS = 3,
    REPLICA_QUAT_COMPONENTS = 4,
    REPLICA_POSE_TYPE = 1,
    REPLICA_MASK_BITS = sizeof(uint64_t) * CHAR_BIT,
    REPLICA_MASK_WORDS = (REPLICA_BATCH + REPLICA_MASK_BITS - 1) / REPLICA_MASK_BITS
};
static const double REPLICA_SAMPLE_MAX = INT16_MAX;
static const float REPLICA_ROTATION_TOLERANCE = 0.001f;
/* C11 exception: both static initializers need a constant expression. A const float
 * object is not one in C, and an enum would discard fractional metres. */
#define REPLICA_POSE_EXTENT ((float)INT16_MAX / (float)REPLICA_CENTIMETRES_PER_M)

static const replica_field_t REPLICA_POSE_FIELDS[] = {
    {.offset = offsetof(replica_pose_t, position), .kind = REPLICA_VEC3,
     .extent = REPLICA_POSE_EXTENT},
    {.offset = offsetof(replica_pose_t, velocity), .kind = REPLICA_VEC3,
     .extent = REPLICA_POSE_EXTENT},
    {.offset = offsetof(replica_pose_t, rotation), .kind = REPLICA_QUAT, .extent = 1},
    {.offset = offsetof(replica_pose_t, teleport), .kind = REPLICA_FLAG, .extent = 1}
};
const replica_schema_t REPLICA_POSE = {
    .type = REPLICA_POSE_TYPE, .object_bytes = sizeof(replica_pose_t),
    .fields = REPLICA_POSE_FIELDS,
    .count = sizeof(REPLICA_POSE_FIELDS) / sizeof(REPLICA_POSE_FIELDS[0])
};

/* The mask can prove absence. A collision always falls back to the exact IDs. */
typedef struct {
    uint64_t mask[REPLICA_MASK_WORDS];
    const uint8_t *state;
    size_t stride;
} replica_ids_t;

/* Stage only the described fields. Never copy an application's undeclared bytes. */
typedef struct {
    uint8_t bytes[sizeof(quat_t)];
} replica_value_t;

_Static_assert(sizeof(vec3_t) <= sizeof(quat_t), "Vector storage must fit a decoded value");
_Static_assert(REPLICA_SEND_HISTORY <= sizeof(uint64_t) * CHAR_BIT, "One bit per retained send");

/* Check one field against the object and all earlier fields. */
static bool replica_is_field(const replica_schema_t *schema, size_t index);

/* Count wire bytes for one validated field. */
static size_t replica_field_size(replica_kind_t kind);

/* Recognize an empty slot or a completed reuse quarantine. */
static bool replica_is_available(const replica_binding_t *entry, uint32_t tick);

/* Prevent two live IDs from referring to the same local generation. */
static bool replica_is_conflict(const replica_binding_t *entry, replica_binding_t binding);

/* Resolve hysteresis in double precision without squaring a float distance. */
static replica_status_t replica_distance(const replica_view_t *view, bool *out,
                                         bool visible, vec3_t position);

/* Keep the next send index and retained count within the exact history. */
static bool replica_is_history(const replica_queue_t *queue);

/* Resolve a tick to its recent send bit. A zero result leaves periodic matching available. */
static uint64_t replica_receipt_bit(const replica_queue_t *queue, uint32_t tick);

/* Only changes in visibility require a delivery receipt. */
static bool replica_is_transition(replica_op_t op);

/* Retain an older pending event until a transmission containing it is confirmed. */
static void replica_resolve(replica_item_t *item, replica_op_t previous,
                            replica_receipt_t receipt);

/* Check that a typed stream matches the frame history on this endpoint. */
static bool replica_is_stream(const snapshot_t *history, const replica_schema_t *schema);

/* Stage a bounded set of distinct IDs in descending priority. */
static replica_status_t replica_prepare(replica_queue_t *queue, size_t *last,
                                        snapshot_layout_t layout);

/* Keep snapshot failure classes visible in the replica status domain. */
static replica_status_t replica_from_snapshot(snapshot_status_t status);

/* Advance the queue only after the snapshot was successfully committed. */
static void replica_advance(replica_queue_t *queue, size_t last, uint32_t tick);

/* Require canonical fields and unique IDs before publishing a staged frame. */
static bool replica_check(const uint8_t *state, snapshot_layout_t layout, const void *context);

/* Decode one slot into temporary values. NULL values requests validation only. */
static bool replica_decode(const replica_schema_t *schema, replica_value_t *values,
                           snapshot_view_t record, uint32_t id);

/* Read a network ID at a verified record boundary. */
static uint32_t replica_id(const uint8_t *record);

/* Publish only the fields named by the schema, after the entire record is valid. */
static void replica_copy_fields(const replica_schema_t *schema, uint8_t *object,
                                const replica_value_t *values);

/* Copy only the bytes owned by one field. */
static void replica_publish(uint8_t *dst, const replica_value_t *value, replica_kind_t kind);

/* Return the local field width or zero for an unknown kind. */
static size_t replica_local_size(replica_kind_t kind);

/* Use the unit interval for quaternion components and the schema range otherwise. */
static double replica_extent(const replica_field_t *field);

/* Count components in a validated numeric field. */
static size_t replica_components(replica_kind_t kind);

/* Accept a retained send bit, an exact anchor or a verified periodic tick. */
static bool replica_confirms(const replica_item_t *item, replica_receipt_t receipt);

/* Prefer the longest eligible wait, breaking ties by index. */
static size_t replica_choose(const replica_queue_t *queue, size_t previous);

/* Stage one selected row, rejecting any repeated network id. */
static replica_status_t replica_stage(const replica_queue_t *queue, replica_ids_t *seen,
                                       size_t slot, const replica_item_t *item);

/* Pack one nonempty record into zero-filled scratch. */
static bool replica_pack(const replica_schema_t *schema, uint8_t *dst, const replica_item_t *item);

/* Record a previously unseen ID. Collisions require an exact comparison with prior slots. */
static bool replica_note_id(replica_ids_t *seen, size_t count, uint32_t id);

/* Expire exact receipts before their old tick values can alias a future transmission. */
static void replica_remember(replica_queue_t *queue, uint32_t tick);

/* Test priority order at a fixed send boundary. */
static bool replica_before(const replica_queue_t *queue, size_t a, size_t b);

/* Mark the successful transmission, preserving a periodic event run. */
static void replica_mark(replica_item_t *item, uint32_t tick);

/* Account for one eligible item that did not fit. */
static void replica_wait(replica_item_t *item, uint32_t tick);

/* Require zero payload for empty slots and despawns. */
static bool replica_is_empty(snapshot_view_t record);

/* Decode a canonical field into its aligned local representation when requested. */
static bool replica_unpack_field(uint8_t *dst, const replica_field_t *field, const uint8_t *src);

/* Choose the earliest equally weighted slot in the prefix without revisiting the suffix. */
static size_t replica_prefix(const replica_item_t *items, size_t previous, size_t best,
                             uint32_t high);

/* Serialize a single field from an unaligned object. */
static bool replica_pack_field(uint8_t *out, const replica_field_t *field, const uint8_t *src);

/* Validate numeric components before staging the typed result. */
static bool replica_store(uint8_t *dst, replica_kind_t kind, const float *components);

/* Load the components of one application field, normalizing quaternion inputs. */
static bool replica_load(float *components, replica_kind_t kind, const uint8_t *src);

static const snapshot_policy_t REPLICA_RECORDS = {.accept = replica_check};

size_t replica_stride(const replica_schema_t *schema)
{
    if (!schema || !schema->fields || !schema->count || schema->count > REPLICA_FIELDS)
        return 0;
    size_t bytes = REPLICA_PREFIX;
    for (size_t i = 0; i < schema->count; ++i) {
        if (!replica_is_field(schema, i))
            return 0;
        bytes += replica_field_size(schema->fields[i].kind);
    }
    return bytes <= UINT8_MAX ? bytes : 0;
}

replica_status_t replica_bind(replica_binding_t *table, size_t count, uint32_t tick,
                              replica_binding_t binding)
{
    if (!table || !binding.id || nn_ref_is_none(binding.local) || !binding.local.generation)
        return REPLICA_ERR_ARG;
    replica_binding_t *slot = NULL;
    for (size_t i = 0; i < count; i++) {
        replica_binding_t *entry = &table[i];
        if (replica_is_available(entry, tick)) {
            slot = !slot || entry->id == binding.id ? entry : slot;
            continue;
        }
        if (replica_is_conflict(entry, binding))
            return REPLICA_ERR_ID;
    }
    if (!slot)
        return REPLICA_ERR_SPACE;
    binding.retired = 0;
    binding.live = true;
    *slot = binding;
    return REPLICA_OK;
}

replica_status_t replica_retire(replica_binding_t *table, size_t count, uint32_t tick, uint32_t id)
{
    if (table == NULL || id == 0)
        return REPLICA_ERR_ARG;
    for (size_t i = 0; i < count; i++) {
        if (table[i].live && table[i].id == id) {
            table[i].live = false;
            table[i].retired = tick;
            table[i].local = NN_REF_NONE;
            return REPLICA_OK;
        }
    }
    return REPLICA_ERR_ID;
}

const replica_binding_t *replica_lookup(const replica_binding_t *table, size_t count, uint32_t id)
{
    if (!table || !id)
        return NULL;
    for (size_t i = 0; i < count; i++) {
        if (table[i].live && table[i].id == id)
            return &table[i];
    }
    return NULL;
}

replica_status_t replica_interest(const replica_view_t *view, replica_item_t *item,
                                  vec3_t position)
{
    if (!view || !item || !item->id)
        return REPLICA_ERR_ARG;
    bool next = false;
    if (view->policy) {
        const replica_policy_t *policy = view->policy;
        if (!policy->includes)
            return REPLICA_ERR_ARG;
        next = policy->includes(view->context, item->id, item->visible);
    } else {
        replica_status_t status = replica_distance(view, &next, item->visible, position);
        if (status != REPLICA_OK)
            return status;
    }
    replica_op_t op = next ? REPLICA_UPDATE : REPLICA_DESPAWN;
    return replica_deliver(&item->visible, &item->op, op);
}

replica_status_t replica_deliver(bool *visible, replica_op_t *out, replica_op_t op)
{
    if (!visible || !out || op < REPLICA_SKIP || op > REPLICA_DESPAWN)
        return REPLICA_ERR_ARG;
    if (op == REPLICA_SKIP) {
        *out = REPLICA_SKIP;
        return REPLICA_OK;
    }
    bool next = op != REPLICA_DESPAWN;
    if (*visible == next)
        *out = next ? REPLICA_UPDATE : REPLICA_SKIP;
    else
        *out = next ? REPLICA_SPAWN : REPLICA_DESPAWN;
    *visible = next;
    return REPLICA_OK;
}

replica_status_t replica_receipt(const replica_queue_t *queue, replica_receipt_t *out,
                                 const uint32_t *ack)
{
    if (!queue || !out || !replica_is_history(queue))
        return REPLICA_ERR_ARG;
    replica_receipt_t receipt = {0};
    size_t latest = (queue->next + REPLICA_SEND_HISTORY - 1) % REPLICA_SEND_HISTORY;
    if (ack && queue->retained && queue->ticks[latest] - *ack <= INT32_MAX) {
        receipt.valid = true;
        receipt.tick = *ack;
        receipt.bit = replica_receipt_bit(queue, *ack);
    }
    *out = receipt;
    return REPLICA_OK;
}

replica_status_t replica_watch(replica_item_t *item, const replica_view_t *view, vec3_t position,
                               replica_receipt_t receipt)
{
    if (!item)
        return REPLICA_ERR_ARG;
    replica_op_t previous = item->op;
    replica_status_t status = replica_interest(view, item, position);
    if (status != REPLICA_OK)
        return status;
    if (replica_is_transition(item->op)) {
        item->has_run = false;
        item->events = 0;
    } else if (replica_is_transition(previous)) {
        replica_resolve(item, previous, receipt);
    }
    return REPLICA_OK;
}

replica_status_t replica_layout(const replica_schema_t *schema, snapshot_layout_t *out,
                                size_t budget, size_t entities)
{
    size_t stride = replica_stride(schema);
    if (!out || !stride || !entities)
        return REPLICA_ERR_ARG;
    if (budget < SNAPSHOT_HEADER_BYTES + stride)
        return REPLICA_ERR_SPACE;
    size_t count = (budget - SNAPSHOT_HEADER_BYTES) / stride;
    if (count > entities)
        count = entities;
    if (count > REPLICA_BATCH)
        count = REPLICA_BATCH;
    *out = (snapshot_layout_t){
        .type = schema->type, .count = (uint16_t)count, .stride = (uint8_t)stride
    };
    return REPLICA_OK;
}

replica_status_t replica_send(snapshot_t *history, snapshot_output_t output,
                              replica_queue_t *queue, snapshot_tick_t stamp)
{
    if (!queue || !queue->scratch || !queue->items || !output.bytes || !output.written ||
        !replica_is_stream(history, queue->schema) || !replica_is_history(queue))
        return REPLICA_ERR_ARG;
    if (history->state_bytes > queue->capacity)
        return REPLICA_ERR_SPACE;
    size_t last = queue->count;
    replica_status_t status = replica_prepare(queue, &last, history->layout);
    if (status != REPLICA_OK)
        return status;
    snapshot_view_t state = {.bytes = queue->scratch, .size = history->state_bytes};
    snapshot_status_t sent = snapshot_encode(history, output, stamp, state);
    if (sent != SNAPSHOT_OK)
        return replica_from_snapshot(sent);
    replica_advance(queue, last, stamp.tick);
    return REPLICA_OK;
}

replica_status_t replica_receive(snapshot_t *history, snapshot_scratch_t scratch,
                                 const replica_schema_t *schema, snapshot_view_t wire)
{
    if (!replica_is_stream(history, schema))
        return REPLICA_ERR_ARG;
    snapshot_check_t check = {.policy = &REPLICA_RECORDS, .context = schema};
    return replica_from_snapshot(snapshot_decode_checked(history, scratch, wire, check));
}

replica_status_t replica_read(const replica_schema_t *schema, replica_output_t output,
                              snapshot_view_t record)
{
    if (!record.bytes || !record.size || record.size != replica_stride(schema) ||
        !output.id || !output.op || !output.object)
        return REPLICA_ERR_ARG;
    replica_value_t values[REPLICA_FIELDS] = {0};
    uint32_t id = replica_id(record.bytes);
    bool valid = replica_decode(schema, values, record, id);
    if (!valid)
        return REPLICA_ERR_VALUE;
    *output.id = id;
    *output.op = (replica_op_t)record.bytes[0];
    if (*output.op == REPLICA_UPDATE || *output.op == REPLICA_SPAWN)
        replica_copy_fields(schema, output.object, values);
    return REPLICA_OK;
}

static bool replica_is_field(const replica_schema_t *schema, size_t index)
{
    assert(schema && index < schema->count);
    const replica_field_t *field = &schema->fields[index];
    size_t width = replica_local_size(field->kind);
    if (!width || width > schema->object_bytes || field->offset > schema->object_bytes - width)
        return false;
    if (field->kind == REPLICA_VEC3 || field->kind == REPLICA_FLOAT) {
        if (!isfinite(field->extent) || field->extent <= 0)
            return false;
    }
    for (size_t i = 0; i < index; ++i) {
        const replica_field_t *prior = &schema->fields[i];
        if (field->offset < prior->offset + replica_local_size(prior->kind) &&
            prior->offset < field->offset + width)
            return false;
    }
    return true;
}

static size_t replica_field_size(replica_kind_t kind)
{
    return kind == REPLICA_FLAG ? 1 : replica_components(kind) * sizeof(uint16_t);
}

static bool replica_is_available(const replica_binding_t *entry, uint32_t tick)
{
    assert(entry);
    uint32_t age = tick - entry->retired;
    return !entry->live && (!entry->id || (age >= SNAPSHOT_HISTORY && age <= INT32_MAX));
}

static bool replica_is_conflict(const replica_binding_t *entry, replica_binding_t binding)
{
    assert(entry && binding.id);
    return entry->id == binding.id ||
           (entry->live && entry->local.slot == binding.local.slot &&
            entry->local.generation == binding.local.generation);
}

static replica_status_t replica_distance(const replica_view_t *view, bool *out,
                                         bool visible, vec3_t position)
{
    assert(view && out);
    if (!isfinite(view->enter_m) || !isfinite(view->leave_m) ||
        view->enter_m < 0 || view->leave_m < view->enter_m)
        return REPLICA_ERR_ARG;
    double x = (double)position.x - view->origin.x;
    double y = (double)position.y - view->origin.y;
    double z = (double)position.z - view->origin.z;
    double distance = x * x + y * y + z * z;
    if (!isfinite(distance))
        return REPLICA_ERR_ARG;
    double radius = visible ? view->leave_m : view->enter_m;
    *out = distance <= radius * radius;
    return REPLICA_OK;
}

static bool replica_is_history(const replica_queue_t *queue)
{
    assert(queue);
    return queue->next < REPLICA_SEND_HISTORY && queue->retained <= REPLICA_SEND_HISTORY;
}

static uint64_t replica_receipt_bit(const replica_queue_t *queue, uint32_t tick)
{
    assert(replica_is_history(queue));
    for (size_t age = 0; age < queue->retained; age++) {
        size_t slot = (queue->next + REPLICA_SEND_HISTORY - age - 1) % REPLICA_SEND_HISTORY;
        if (queue->ticks[slot] == tick)
            return UINT64_C(1) << age;
    }
    return 0;
}

static bool replica_is_transition(replica_op_t op)
{
    return op == REPLICA_SPAWN || op == REPLICA_DESPAWN;
}

static void replica_resolve(replica_item_t *item, replica_op_t previous,
                            replica_receipt_t receipt)
{
    assert(item && replica_is_transition(previous));
    assert(!replica_is_transition(item->op));
    if (replica_confirms(item, receipt)) {
        item->has_run = false;
        return;
    }
    /* A late reply beyond the last irregular anchor starts a new run. */
    if (receipt.valid && item->has_run && !item->event_period &&
        receipt.tick - item->first_event <= INT32_MAX)
        item->first_event = item->last_event;
    item->op = previous;
}

static bool replica_is_stream(const snapshot_t *history, const replica_schema_t *schema)
{
    if (!history || !history->storage || !schema)
        return false;
    snapshot_layout_t layout = history->layout;
    return layout.type == schema->type && layout.count && layout.count <= REPLICA_BATCH &&
           layout.stride && layout.stride == replica_stride(schema) &&
           history->state_bytes == (size_t)layout.count * layout.stride;
}

static replica_status_t replica_prepare(replica_queue_t *queue, size_t *last,
                                        snapshot_layout_t layout)
{
    assert(queue && last && *last == queue->count);
    assert(layout.count <= REPLICA_BATCH && layout.stride >= REPLICA_PREFIX);
    replica_ids_t seen = {.state = queue->scratch, .stride = layout.stride};
    memset(queue->scratch, 0, (size_t)layout.count * layout.stride);
    for (size_t slot = 0; slot < layout.count; slot++) {
        *last = replica_choose(queue, *last);
        if (*last == queue->count)
            break;
        replica_status_t status = replica_stage(queue, &seen, slot, &queue->items[*last]);
        if (status != REPLICA_OK)
            return status;
    }
    return REPLICA_OK;
}

static replica_status_t replica_from_snapshot(snapshot_status_t status)
{
    switch (status) {
    case SNAPSHOT_OK:
        return REPLICA_OK;
    case SNAPSHOT_ERR_SPACE:
        return REPLICA_ERR_SPACE;
    case SNAPSHOT_ERR_FORMAT:
        return REPLICA_ERR_FORMAT;
    case SNAPSHOT_ERR_ORDER:
        return REPLICA_ERR_ORDER;
    case SNAPSHOT_ERR_BASE:
        return REPLICA_ERR_BASE;
    case SNAPSHOT_ERR_RANGE:
        return REPLICA_ERR_RANGE;
    default:
        return REPLICA_ERR_ARG;
    }
}

static void replica_advance(replica_queue_t *queue, size_t last, uint32_t tick)
{
    assert(queue && queue->items && last <= queue->count);
    assert(replica_is_history(queue));
    replica_remember(queue, tick);
    for (size_t i = 0; i < queue->count; i++) {
        if (i == last)
            continue;
        replica_item_t *item = &queue->items[i];
        if (item->op == REPLICA_SKIP || last == queue->count || replica_before(queue, i, last))
            replica_mark(item, tick);
        else
            replica_wait(item, tick);
    }
    if (last < queue->count)
        replica_mark(&queue->items[last], tick);
}

static bool replica_check(const uint8_t *state, snapshot_layout_t layout, const void *context)
{
    assert(state && context);
    assert(layout.count <= REPLICA_BATCH && layout.stride >= REPLICA_PREFIX);
    const replica_schema_t *schema = context;
    replica_ids_t seen = {.state = state, .stride = layout.stride};
    for (size_t i = 0; i < layout.count; i++) {
        const uint8_t *bytes = state + i * layout.stride;
        snapshot_view_t record = {.bytes = bytes, .size = layout.stride};
        uint32_t id = replica_id(bytes);
        bool valid = replica_decode(schema, NULL, record, id);
        if (!valid)
            return false;
        bool unique = replica_note_id(&seen, i, id);
        if (!unique)
            return false;
    }
    return true;
}

static bool replica_decode(const replica_schema_t *schema, replica_value_t *values,
                           snapshot_view_t record, uint32_t id)
{
    assert(schema && schema->count <= REPLICA_FIELDS);
    assert(record.bytes && record.size >= REPLICA_PREFIX);
    uint8_t op = record.bytes[0];
    if (op > REPLICA_DESPAWN || (op == REPLICA_SKIP) != (id == 0))
        return false;
    if (op == REPLICA_SKIP || op == REPLICA_DESPAWN)
        return replica_is_empty(record);
    const uint8_t *field = record.bytes + REPLICA_PREFIX;
    for (size_t i = 0; i < schema->count; i++) {
        uint8_t *dst = values ? values[i].bytes : NULL;
        bool valid = replica_unpack_field(dst, &schema->fields[i], field);
        if (!valid)
            return false;
        field += replica_field_size(schema->fields[i].kind);
    }
    return true;
}

static uint32_t replica_id(const uint8_t *record)
{
    assert(record);
    return snapshot_read32(record + 1);
}

static void replica_copy_fields(const replica_schema_t *schema, uint8_t *object,
                                const replica_value_t *values)
{
    assert(object && values);
    assert(schema && schema->count <= REPLICA_FIELDS);
    for (size_t i = 0; i < schema->count; ++i) {
        const replica_field_t *field = &schema->fields[i];
        replica_publish(object + field->offset, &values[i], field->kind);
    }
}

static void replica_publish(uint8_t *dst, const replica_value_t *value, replica_kind_t kind)
{
    assert(dst && value);
    size_t bytes = replica_local_size(kind);
    assert(bytes > 0 && bytes <= sizeof(value->bytes));
    memcpy(dst, value->bytes, bytes);
}

static size_t replica_local_size(replica_kind_t kind)
{
    switch (kind) {
    case REPLICA_FLOAT:
        return sizeof(float);
    case REPLICA_VEC3:
        return sizeof(vec3_t);
    case REPLICA_QUAT:
        return sizeof(quat_t);
    case REPLICA_FLAG:
        return sizeof(uint8_t);
    default:
        return 0;
    }
}

static double replica_extent(const replica_field_t *field)
{
    assert(field && field->kind != REPLICA_FLAG);
    return field->kind == REPLICA_QUAT ? 1 : field->extent;
}

static size_t replica_components(replica_kind_t kind)
{
    if (kind == REPLICA_QUAT)
        return REPLICA_QUAT_COMPONENTS;
    return kind == REPLICA_VEC3 ? REPLICA_VECTOR_COMPONENTS : 1;
}

static bool replica_confirms(const replica_item_t *item, replica_receipt_t receipt)
{
    assert(item);
    if (!receipt.valid)
        return false;
    if (receipt.bit)
        return (item->events & receipt.bit) != 0;
    if (!item->has_run)
        return false;
    if (receipt.tick == item->first_event)
        return true;
    uint32_t age = item->last_event - receipt.tick;
    uint32_t span = item->last_event - item->first_event;
    return item->event_period && age <= span && age % item->event_period == 0;
}

static size_t replica_choose(const replica_queue_t *queue, size_t previous)
{
    assert(queue && queue->items && previous <= queue->count);
    const replica_item_t *items = queue->items;
    size_t end = queue->count;
    size_t best = end;
    size_t start = previous == end ? 0 : previous + 1;
    uint32_t wait = previous == end ? UINT32_MAX : items[previous].skipped;
    uint32_t high = 0;

    /* An equal wait in the suffix wins immediately. Retain the best lower wait. */
    for (size_t i = start; i < end; i++) {
        uint32_t age = items[i].skipped;
        if (items[i].op == REPLICA_SKIP || age > wait)
            continue;
        if (age == wait)
            return i;
        if (best != end && age <= high)
            continue;
        high = age;
        best = i;
    }
    if (start == 0 || wait == 0)
        return best;
    return replica_prefix(items, previous, best, high);
}

static replica_status_t replica_stage(const replica_queue_t *queue, replica_ids_t *seen,
                                       size_t slot, const replica_item_t *item)
{
    assert(queue && seen && item);
    assert(seen->state == queue->scratch && slot < REPLICA_BATCH);
    uint8_t *record = queue->scratch + slot * seen->stride;
    bool valid = replica_pack(queue->schema, record, item);
    if (!valid)
        return REPLICA_ERR_ARG;
    bool unique = replica_note_id(seen, slot, item->id);
    return unique ? REPLICA_OK : REPLICA_ERR_ID;
}

static bool replica_pack(const replica_schema_t *schema, uint8_t *dst, const replica_item_t *item)
{
    assert(schema && dst && item);
    assert(schema->count <= REPLICA_FIELDS);
    if (!item->id || item->op < REPLICA_SPAWN || item->op > REPLICA_DESPAWN)
        return false;
    dst[0] = (uint8_t)item->op;
    snapshot_write32(dst + 1, item->id);
    if (item->op == REPLICA_DESPAWN)
        return true;
    if (!item->object)
        return false;
    dst += REPLICA_PREFIX;
    for (size_t i = 0; i < schema->count; i++) {
        const replica_field_t *field = &schema->fields[i];
        bool valid = replica_pack_field(dst, field, item->object);
        if (!valid)
            return false;
        dst += replica_field_size(field->kind);
    }
    return true;
}

static bool replica_note_id(replica_ids_t *seen, size_t count, uint32_t id)
{
    assert(seen && seen->state && seen->stride >= REPLICA_PREFIX);
    assert(count < REPLICA_BATCH);
    if (!id)
        return true;
    /* Fold slot and generation bytes together so aligned ids use the whole mask. */
    uint32_t folded = id ^ (id >> REPLICA_HALF_ID_BITS);
    size_t index = (folded ^ (folded >> CHAR_BIT)) % REPLICA_BATCH;
    uint64_t *word = &seen->mask[index / REPLICA_MASK_BITS];
    uint64_t bit = UINT64_C(1) << (index % REPLICA_MASK_BITS);
    if (!(*word & bit)) {
        *word |= bit;
        return true;
    }
    const uint8_t *current = seen->state + count * seen->stride + 1;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *previous = seen->state + i * seen->stride + 1;
        if (!memcmp(previous, current, sizeof(id)))
            return false;
    }
    return true;
}

static void replica_remember(replica_queue_t *queue, uint32_t tick)
{
    assert(queue && replica_is_history(queue));
    queue->ticks[queue->next] = tick;
    queue->next = (queue->next + 1) % REPLICA_SEND_HISTORY;
    if (queue->retained < REPLICA_SEND_HISTORY)
        queue->retained++;
    for (size_t i = 1; i < REPLICA_SEND_HISTORY && queue->retained > 1; i++) {
        size_t tail = queue->next + REPLICA_SEND_HISTORY - queue->retained;
        if (tick - queue->ticks[tail % REPLICA_SEND_HISTORY] <= INT32_MAX)
            break;
        queue->retained--;
    }
}

static bool replica_before(const replica_queue_t *queue, size_t a, size_t b)
{
    assert(queue && a < queue->count && b < queue->count);
    uint32_t x = queue->items[a].skipped;
    uint32_t y = queue->items[b].skipped;
    return x > y || (x == y && a < b);
}

static void replica_mark(replica_item_t *item, uint32_t tick)
{
    assert(item);
    assert(item->op >= REPLICA_SKIP && item->op <= REPLICA_DESPAWN);
    item->skipped = 0;
    if (!replica_is_transition(item->op))
        return;
    uint32_t interval = tick - item->last_event;
    if (!item->has_run || tick - item->first_event > INT32_MAX) {
        item->first_event = tick;
        item->event_period = 0;
    } else if (item->last_event == item->first_event) {
        item->event_period = interval;
    } else if (item->event_period != interval) {
        item->event_period = 0;
    }
    item->events = (item->events << 1) | 1;
    item->last_event = tick;
    item->has_run = true;
}

static void replica_wait(replica_item_t *item, uint32_t tick)
{
    assert(item && item->op != REPLICA_SKIP);
    if (item->has_run && tick - item->first_event > INT32_MAX)
        item->has_run = false;
    item->events <<= 1;
    if (item->skipped < UINT32_MAX)
        item->skipped++;
}

static bool replica_is_empty(snapshot_view_t record)
{
    assert(record.bytes && record.size >= REPLICA_PREFIX);
    for (size_t i = REPLICA_PREFIX; i < record.size; i++) {
        if (record.bytes[i])
            return false;
    }
    return true;
}

static bool replica_unpack_field(uint8_t *dst, const replica_field_t *field, const uint8_t *src)
{
    assert(field && src);
    if (field->kind == REPLICA_FLAG) {
        if (*src > 1)
            return false;
        if (dst)
            dst[0] = *src;
        return true;
    }
    double extent = replica_extent(field);
    float components[REPLICA_QUAT_COMPONENTS] = {0};
    size_t count = replica_components(field->kind);
    for (size_t i = 0; i < count; i++) {
        uint16_t code = snapshot_read16(src);
        if (code == UINT16_MAX)
            return false;
        components[i] = (float)((code - REPLICA_SAMPLE_MAX) * extent / REPLICA_SAMPLE_MAX);
        src += sizeof(uint16_t);
    }
    return replica_store(dst, field->kind, components);
}

static size_t replica_prefix(const replica_item_t *items, size_t previous, size_t best,
                             uint32_t high)
{
    assert(items);
    uint32_t wait = items[previous].skipped;
    for (size_t i = previous; i > 0; --i) {
        size_t index = i - 1;
        uint32_t age = items[index].skipped;
        if (items[index].op != REPLICA_SKIP && age < wait && age >= high) {
            high = age;
            best = index;
        }
    }
    return best;
}

static bool replica_pack_field(uint8_t *out, const replica_field_t *field, const uint8_t *src)
{
    assert(out && field && src);
    src += field->offset;
    if (field->kind == REPLICA_FLAG) {
        *out = *src;
        return *src <= 1;
    }
    float components[REPLICA_QUAT_COMPONENTS] = {0};
    bool valid = replica_load(components, field->kind, src);
    if (!valid)
        return false;
    double extent = replica_extent(field);
    size_t count = replica_components(field->kind);
    for (size_t i = 0; i < count; i++) {
        double value = components[i];
        if (!isfinite(value) || fabs(value) > extent)
            return false;
        double scaled = round(value * REPLICA_SAMPLE_MAX / extent);
        uint16_t code = (uint16_t)(scaled + REPLICA_SAMPLE_MAX);
        snapshot_write16(out, code);
        out += sizeof(code);
    }
    return true;
}

static bool replica_store(uint8_t *dst, replica_kind_t kind, const float *components)
{
    assert(components);
    assert(kind != REPLICA_FLAG);
    if (kind == REPLICA_FLOAT) {
        if (dst)
            memcpy(dst, components, sizeof(float));
        return true;
    }
    float z = components[REPLICA_VECTOR_COMPONENTS - 1];
    vec3_t vector = vec_make(components[0], components[1], z);
    if (kind == REPLICA_VEC3) {
        if (dst)
            memcpy(dst, &vector, sizeof(vector));
        return true;
    }
    quat_t rotation = {.imaginary = vector, .w = components[REPLICA_VECTOR_COMPONENTS]};
    float length_sq = vec_dot(vector, vector) + rotation.w * rotation.w;
    if (fabsf(length_sq - 1) > REPLICA_ROTATION_TOLERANCE)
        return false;
    quat_status_t status = quat_normalize(&rotation, rotation);
    if (status != QUAT_OK)
        return false;
    if (dst)
        memcpy(dst, &rotation, sizeof(rotation));
    return true;
}

static bool replica_load(float *components, replica_kind_t kind, const uint8_t *src)
{
    assert(components && src);
    assert(kind != REPLICA_FLAG);
    if (kind == REPLICA_FLOAT) {
        memcpy(components, src, sizeof(float));
        return true;
    }
    vec3_t vector = {0};
    if (kind == REPLICA_QUAT) {
        quat_t rotation = {0};
        memcpy(&rotation, src, sizeof(rotation));
        quat_status_t status = quat_normalize(&rotation, rotation);
        if (status != QUAT_OK)
            return false;
        components[REPLICA_VECTOR_COMPONENTS] = rotation.w;
        vector = rotation.imaginary;
    } else {
        memcpy(&vector, src, sizeof(vector));
    }
    components[0] = vector.x;
    components[1] = vector.y;
    components[REPLICA_VECTOR_COMPONENTS - 1] = vector.z;
    return true;
}
