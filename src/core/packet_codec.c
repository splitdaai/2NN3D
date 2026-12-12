/* Fixed-width directional fields and per-peer wire accounting over caller-supplied time. */
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/packet_codec.h"

enum {
    AXIS_BITS = 10,
    AXIS_MAX = (1 << (AXIS_BITS - 1)) - 1,
    AXIS_MASK = (1 << AXIS_BITS) - 1,
    INDEX_BITS = 2,
    COMPONENTS = 4,
    W_INDEX = 3,
    Z_INDEX = 2,
    QUAT_SCALE_SQ = 2 * AXIS_MAX * AXIS_MAX,
    HALF_STEP_SCALE = 2,
    HALF_STEP_LIMIT = HALF_STEP_SCALE * HALF_STEP_SCALE * QUAT_SCALE_SQ
};
static const double UNIT_TOLERANCE = 0.0001;

_Static_assert(PACKET_UNIT_VECTOR_BITS == 2 * AXIS_BITS, "Two axes form one direction");
_Static_assert(PACKET_QUATERNION_BITS == INDEX_BITS + (COMPONENTS - 1) * AXIS_BITS,
               "Index and three axes form one quaternion");
_Static_assert(PACKET_BUDGET_ITEMS <= sizeof(uint64_t) * PACKET_BYTE_BITS,
               "Selection mask too small");

/* Only the matching destination is non-null. Both use the same transactional field path. */
typedef struct {
    vec3_t *direction;
    quat_t *rotation;
} packet_value_t;

/* Sum squared code centres and the lower edge of each bin in half-step units. */
typedef struct {
    int32_t sum;
    int32_t minimum;
    int32_t largest;
} packet_bounds_t;

/* Commit a directional field only after the code and its backing stream are valid. */
static packet_status_t packet_codec_field(packet_stream_t *stream, packet_value_t value);

/* A zero component lies on the positive side of an octahedron seam. */
static double packet_codec_sign(double value);

/* Fold the hemisphere opposite +Z onto four corners of a square. */
static bool packet_codec_direction(uint32_t *word, vec3_t unit);

/* Reject reserved codes or duplicate edge representations before decoding. */
static bool packet_codec_unfold(vec3_t *unit, uint32_t word);

/* Omit the component with greatest magnitude after choosing its positive sign. */
static bool packet_codec_rotation(uint32_t *word, quat_t unit);

/* Track the smallest possible retained component magnitudes near omitted-axis ties. */
static void packet_codec_accumulate(packet_bounds_t *bounds, int32_t code);

/* Check that some point in the quantization bins permits this omitted component. */
static bool packet_codec_restore(quat_t *unit, uint32_t word);

/* Compute current spend without changing the budget. Reject clocks moving backwards. */
static packet_status_t packet_budget_current(const packet_budget_t *budget, uint32_t *used,
                                             uint64_t now_ms);

/* Clear the expired interval only once the charge has been accepted. */
static void packet_budget_expire(packet_budget_t *budget, uint64_t now_ms);

/* Sort by decreasing priority, retaining caller order on ties. */
static void packet_budget_order(uint8_t *order, const packet_cost_t *items, size_t count);

/* All selected costs are positive. Omit the item array for a header-only plan. */
static bool packet_budget_is_valid_offer(packet_offer_t offer);

packet_status_t packet_unit_vector(packet_stream_t *stream, vec3_t *value)
{
    if (stream == NULL || value == NULL)
        return PACKET_ERR_ARG;
    return packet_codec_field(stream, (packet_value_t){.direction = value});
}

packet_status_t packet_quaternion(packet_stream_t *stream, quat_t *value)
{
    if (stream == NULL || value == NULL)
        return PACKET_ERR_ARG;
    return packet_codec_field(stream, (packet_value_t){.rotation = value});
}

packet_status_t packet_budget_init(packet_budget_t *budget, uint32_t packet_bytes,
                                   uint32_t second_bytes)
{
    if (budget == NULL || packet_bytes == 0 || second_bytes == 0)
        return PACKET_ERR_ARG;
    *budget = (packet_budget_t){.packet_bytes = packet_bytes, .second_bytes = second_bytes};
    return PACKET_OK;
}

packet_status_t packet_budget_plan(const packet_budget_t *budget, packet_plan_t *out,
                                   uint64_t now_ms, packet_offer_t offer)
{
    if (out == NULL || !packet_budget_is_valid_offer(offer))
        return PACKET_ERR_ARG;
    uint32_t used = 0;
    packet_status_t status = packet_budget_current(budget, &used, now_ms);
    if (status != PACKET_OK)
        return status;
    uint32_t available = budget->second_bytes - used;
    if (available > budget->packet_bytes)
        available = budget->packet_bytes;
    uint64_t limit = (uint64_t)available * PACKET_BYTE_BITS;
    if (offer.fixed_bits > limit)
        return PACKET_FULL;
    uint8_t order[PACKET_BUDGET_ITEMS] = {0};
    packet_budget_order(order, offer.items, offer.count);
    packet_plan_t plan = {.bits = offer.fixed_bits};
    for (size_t j = 0; j < offer.count; ++j) {
        size_t index = order[j];
        size_t cost = offer.items[index].bits;
        if (cost > limit - plan.bits || cost > SIZE_MAX - plan.bits)
            continue;
        plan.selected |= UINT64_C(1) << index;
        plan.bits += cost;
    }
    if (offer.count != 0 && plan.selected == 0)
        return PACKET_FULL;
    plan.bytes = plan.bits / PACKET_BYTE_BITS + (plan.bits % PACKET_BYTE_BITS != 0);
    *out = plan;
    return PACKET_OK;
}

packet_status_t packet_budget_charge(packet_budget_t *budget, uint64_t now_ms, size_t bytes)
{
    if (bytes == 0)
        return PACKET_ERR_ARG;
    uint32_t used = 0;
    packet_status_t status = packet_budget_current(budget, &used, now_ms);
    if (status != PACKET_OK)
        return status;
    if (bytes > budget->packet_bytes || bytes > budget->second_bytes - used)
        return PACKET_FULL;
    packet_budget_expire(budget, now_ms);
    budget->spent[now_ms % PACKET_BUDGET_MS] += (uint32_t)bytes;
    budget->used = used + (uint32_t)bytes;
    budget->last_ms = now_ms;
    return PACKET_OK;
}

static packet_status_t packet_codec_field(packet_stream_t *stream, packet_value_t value)
{
    assert(stream != NULL && (value.direction == NULL) != (value.rotation == NULL));
    bool vector = value.direction != NULL;
    size_t width = vector ? PACKET_UNIT_VECTOR_BITS : PACKET_QUATERNION_BITS;
    packet_stream_t trial = *stream;
    uint32_t word = 0;
    if (trial.mode != PACKET_READ) {
        bool valid = vector ? packet_codec_direction(&word, *value.direction)
                            : packet_codec_rotation(&word, *value.rotation);
        if (!valid)
            return PACKET_ERR_RANGE;
    }
    packet_status_t status = packet_bits(&trial, &word, width);
    if (status != PACKET_OK)
        return status;
    if (trial.mode == PACKET_READ) {
        bool valid = vector ? packet_codec_unfold(value.direction, word)
                            : packet_codec_restore(value.rotation, word);
        if (!valid)
            return PACKET_ERR_FORMAT;
    }
    *stream = trial;
    return PACKET_OK;
}

static double packet_codec_sign(double value)
{
    return value < 0 ? -1 : 1;
}

static bool packet_codec_direction(uint32_t *word, vec3_t unit)
{
    assert(word != NULL);
    double x = unit.x;
    double y = unit.y;
    double z = unit.z;
    double squared = x * x + y * y + z * z;
    if (!isfinite(squared) || fabs(squared - 1) > UNIT_TOLERANCE)
        return false;
    double sum = fabs(x) + fabs(y) + fabs(z);
    double u = x / sum;
    double v = y / sum;
    if (z < 0) {
        u = packet_codec_sign(x) * (1 - fabs(y) / sum);
        v = packet_codec_sign(y) * (1 - fabs(x) / sum);
    }
    int32_t a = (int32_t)round(u * (double)AXIS_MAX);
    int32_t b = (int32_t)round(v * (double)AXIS_MAX);
    /* Rounding onto a boundary erases the other coordinate's sign on unfold. */
    if (abs(a) == AXIS_MAX)
        b = abs(b);
    if (abs(b) == AXIS_MAX)
        a = abs(a);
    *word = (uint32_t)(a + AXIS_MAX) | ((uint32_t)(b + AXIS_MAX) << AXIS_BITS);
    return true;
}

static bool packet_codec_unfold(vec3_t *unit, uint32_t word)
{
    assert(unit != NULL);
    int32_t a = (int32_t)(word & AXIS_MASK) - AXIS_MAX;
    int32_t b = (int32_t)(word >> AXIS_BITS) - AXIS_MAX;
    if (a > AXIS_MAX || b > AXIS_MAX || (abs(a) == AXIS_MAX && b < 0) ||
        (abs(b) == AXIS_MAX && a < 0))
        return false;
    double x = a;
    double y = b;
    double z = AXIS_MAX - abs(a) - abs(b);
    if (z < 0) {
        x = packet_codec_sign(a) * (AXIS_MAX - abs(b));
        y = packet_codec_sign(b) * (AXIS_MAX - abs(a));
    }
    double scale = 1 / sqrt(x * x + y * y + z * z);
    *unit = vec_make((float)(x * scale), (float)(y * scale), (float)(z * scale));
    return true;
}

static bool packet_codec_rotation(uint32_t *word, quat_t unit)
{
    assert(word != NULL);
    const double q[] = {unit.imaginary.x, unit.imaginary.y, unit.imaginary.z, unit.w};
    size_t omitted = 0;
    double squared = 0;
    for (size_t i = 0; i < COMPONENTS; i++) {
        squared += q[i] * q[i];
        if (fabs(q[i]) > fabs(q[omitted]))
            omitted = i;
    }
    if (!isfinite(squared) || fabs(squared - 1) > UNIT_TOLERANCE)
        return false;
    /* The remaining components lie in [-1/sqrt(2), 1/sqrt(2)]. */
    double scale = packet_codec_sign(q[omitted]) * sqrt((double)QUAT_SCALE_SQ / squared);
    *word = (uint32_t)omitted;
    size_t shift = INDEX_BITS;
    for (size_t i = 0; i < COMPONENTS; i++) {
        if (i == omitted)
            continue;
        int32_t code = (int32_t)round(q[i] * scale) + AXIS_MAX;
        *word |= (uint32_t)code << shift;
        shift += AXIS_BITS;
    }
    return true;
}

static void packet_codec_accumulate(packet_bounds_t *bounds, int32_t code)
{
    assert(bounds != NULL && code >= -AXIS_MAX && code <= AXIS_MAX);
    bounds->sum += code * code;
    /* Testing bin centres alone rejects valid rotations near a tie for the largest axis. */
    int32_t inner = code == 0 ? 0 : HALF_STEP_SCALE * abs(code) - 1;
    int32_t lower = inner * inner;
    bounds->minimum += lower;
    if (lower > bounds->largest)
        bounds->largest = lower;
}

static bool packet_codec_restore(quat_t *unit, uint32_t word)
{
    assert(unit != NULL);
    size_t omitted = word & (COMPONENTS - 1);
    word >>= INDEX_BITS;
    packet_bounds_t bounds = {0};
    double scale = 1 / sqrt((double)QUAT_SCALE_SQ);
    float q[COMPONENTS] = {0};
    for (size_t i = 0; i < COMPONENTS; i++) {
        if (i == omitted)
            continue;
        int32_t code = (int32_t)(word & AXIS_MASK) - AXIS_MAX;
        if (code > AXIS_MAX)
            return false;
        word >>= AXIS_BITS;
        q[i] = (float)(code * scale);
        packet_codec_accumulate(&bounds, code);
    }
    if (bounds.sum >= QUAT_SCALE_SQ || bounds.minimum + bounds.largest > HALF_STEP_LIMIT)
        return false;
    q[omitted] = (float)(sqrt((double)(QUAT_SCALE_SQ - bounds.sum)) * scale);
    *unit = (quat_t){
        .imaginary = {.x = q[0], .y = q[1], .z = q[Z_INDEX]}, .w = q[W_INDEX]
    };
    return true;
}

static packet_status_t packet_budget_current(const packet_budget_t *budget, uint32_t *used,
                                             uint64_t now_ms)
{
    assert(used != NULL);
    if (!budget || !budget->packet_bytes || !budget->second_bytes)
        return PACKET_ERR_ARG;
    if (now_ms < budget->last_ms)
        return PACKET_ERR_TIME;
    uint64_t elapsed = now_ms - budget->last_ms;
    uint32_t total = 0;
    if (elapsed < PACKET_BUDGET_MS) {
        total = budget->used;
        for (uint64_t ago = 0; ago < elapsed; ++ago) {
            size_t slot = (size_t)((now_ms - ago) % PACKET_BUDGET_MS);
            total -= budget->spent[slot];
        }
    }
    if (total > budget->second_bytes)
        return PACKET_ERR_ARG;
    *used = total;
    return PACKET_OK;
}

static void packet_budget_expire(packet_budget_t *budget, uint64_t now_ms)
{
    assert(budget && now_ms >= budget->last_ms);
    uint64_t elapsed = now_ms - budget->last_ms;
    if (!elapsed)
        return;
    if (elapsed >= PACKET_BUDGET_MS) {
        memset(budget->spent, 0, sizeof(budget->spent));
        return;
    }
    size_t start = (size_t)(budget->last_ms % PACKET_BUDGET_MS) + 1;
    size_t count = (size_t)elapsed;
    size_t tail = PACKET_BUDGET_MS - start;
    if (tail > count)
        tail = count;
    if (tail)
        memset(budget->spent + start, 0, tail * sizeof(budget->spent[0]));
    if (count > tail)
        memset(budget->spent, 0, (count - tail) * sizeof(budget->spent[0]));
}

static void packet_budget_order(uint8_t *order, const packet_cost_t *items, size_t count)
{
    assert(order != NULL && count <= PACKET_BUDGET_ITEMS);
    assert(items != NULL || count == 0);
    for (size_t i = 0; i < count; i++) {
        size_t j = i;
        while (j > 0 && items[order[j - 1]].priority < items[i].priority) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = (uint8_t)i;
    }
}

static bool packet_budget_is_valid_offer(packet_offer_t offer)
{
    if (offer.count > PACKET_BUDGET_ITEMS || (offer.count && offer.items == NULL))
        return false;
    if (offer.count == 0)
        return offer.fixed_bits != 0;
    for (size_t i = 0; i < offer.count; ++i) {
        if (offer.items[i].bits == 0)
            return false;
    }
    return true;
}
