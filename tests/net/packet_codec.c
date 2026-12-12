/* Fixed examples, numerical properties, malformed inputs and rolling wire budgets. */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/net.h"
#include "nn3d/packet_codec.h"
#include "packet_test.h"

enum {
    DIRECTION_BYTES = 3,
    ROTATION_BYTES = 4,
    LINK_FIELDS = 2,
    LINK_FRAMES = 2,
    LINK_MASK_BITS = 2,
    LINK_MAX_BYTES = 28,
    LINK_SECOND_BYTES = 54,
    LINK_SEED = 71,
    ITEM_MAX_BITS = 250,
    MAX_FIXED_BITS = 100,
    MAX_CHARGE = 160,
    MAX_STEP_MS = 5,
    AXIS_BITS = 10,
    INDEX_BITS = 2,
    CANARY = 0xad,
    SAMPLES = 65536,
    TRIALS = 10000,
    VECTOR_CODES = 1 << PACKET_UNIT_VECTOR_BITS,
    MAX_DIRECTION_BYTES = 5,
    MAX_PAIR_BYTES = 9,
    RATE_LIMIT = 7000,
    PACKET_LIMIT = 123,
    PRIORITIES = 8
};
typedef struct {
    vec3_t vector;
    quat_t rotation;
    size_t prefix;
    size_t suffix;
} codec_pair_t;

typedef struct {
    double vector_max;
    double rotation_max;
    uint32_t digest;
} codec_results_t;

/* One timestamp per trial. Keep the ledger out of the WebAssembly stack. */
static uint64_t timestamps[TRIALS];
static size_t sizes[TRIALS];

static const double VECTOR_ERROR_RAD = 0.0043;
static const double QUAT_ERROR_RAD = 0.005;
static const uint32_t FNV_OFFSET = UINT32_C(2166136261);
static const uint32_t FNV_PRIME = UINT32_C(16777619);
static const packet_identity_t ID = {.protocol = 0x4d415448, .salt = 73, .version = 1};

/* Encode or decode two adjacent fields with all-one markers at each end. */
static void codec_fields(packet_stream_t *stream, codec_pair_t *pair);
/* Use the same double precision fixture on native and web builds. */
static codec_pair_t codec_pair(uint32_t *seed, size_t index);
/* Compare both signs against the measured size and the independently checked readback. */
static void codec_round_trip(codec_results_t *results, codec_pair_t pair);
/* Exercise each bit cut within the two field kinds. */
static void codec_cuts(size_t prefix, bool rotation);
/* Check the read and write transactions for one shortened backing array. */
static void codec_cut(const uint8_t *full, size_t prefix, size_t limit, bool rotation);
/* Check rolling-budget extremes and plan boundaries. */
static void codec_limits(packet_budget_t *budget, packet_cost_t *costs);
/* Reference priority scan independent of the planner's insertion sort. */
static void codec_priority(packet_plan_t *plan, const packet_cost_t *items,
                           size_t capacity, uint8_t priority);
/* Compare a random plan against the reference. */
static void codec_plan(uint32_t *seed, const packet_budget_t *budget,
                       uint64_t now, size_t available);
/* Return the available bytes from the ledger. */
static size_t codec_available(size_t trial, uint64_t now);
/* Write the selected fields, charge for the full frame and send the result. */
static void codec_send(packet_budget_t *budget, packet_test_endpoint_t end,
                       packet_plan_t plan, uint16_t sequence);
/* Read the simulated datagram and verify the selected fields. */
static void codec_receive(net_t *net, packet_plan_t plan, uint16_t sequence);
/* Check fixed rotation bytes as a separate table from the direction cases. */
static void codec_rotations(void);
/* Produce a reproducible stream of integer samples. */
static uint32_t codec_draw(uint32_t *seed);
/* Map the low bits of one draw to a signed component. */
static float codec_component(uint32_t *seed);
/* Use chord lengths instead of acos near a dot product of one. */
static double codec_direction_error(vec3_t a, vec3_t b);
/* Measure the rotation error after aligning the signs of two unit quaternions. */
static double codec_rotation_error(quat_t a, quat_t b);
/* Check little-endian examples without using a matching decoder as the oracle. */
static void codec_test_wire(void);
/* Decode every possible direction, including all reserved and duplicate encodings. */
static void codec_test_directions(void);
/* Compare measuring, writing and reading at every starting bit offset. */
static void codec_test_round_trip(void);
/* Check arbitrary quaternion bins for valid unit results or transactional rejection. */
static void codec_test_rotation_words(void);
/* Reject one malformed quaternion word without publishing the decoded value. */
static void codec_reject_word(uint32_t word);
/* Reject non-unit inputs, invalid bins, absent buffers and invalid modes. */
static void codec_test_malformed(void);
/* Cut both fields at every bit and byte boundary and check both sides of each buffer. */
static void codec_test_truncation(void);
/* Check exact expiry, stable ties, bit rounding, competing plans and integer extremes. */
static void codec_test_budget_edges(void);
/* Compare to a timestamp list and a separate priority-by-priority scan. */
static void codec_test_ledger(void);
/* Drive the upstream frame serializer and loopback using measured field costs. */
static void codec_test_link(void);

/* Verify a direction code, including canonical re-encoding or a transactional rejection. */
static bool codec_is_direction(uint32_t word);

/* Check one rotation bin and return whether it is representable. */
static bool codec_is_rotation(uint32_t word);

/* Require non-unit inputs to fail without advancing or writing. */
static void codec_reject_component(float component);

int main(void)
{
    codec_test_wire();
    codec_rotations();
    codec_test_directions();
    codec_test_round_trip();
    codec_test_rotation_words();
    codec_test_malformed();
    codec_test_truncation();
    codec_test_budget_edges();
    codec_test_ledger();
    codec_test_link();
    puts("PASS packet codecs and budgets");
    return EXIT_SUCCESS;
}

static uint32_t codec_draw(uint32_t *seed)
{
    enum { LEFT = 13, RIGHT = 17, FINAL = 5 };
    *seed ^= *seed << LEFT;
    *seed ^= *seed >> RIGHT;
    *seed ^= *seed << FINAL;
    return *seed;
}

static float codec_component(uint32_t *seed)
{
    return (float)(codec_draw(seed) & UINT16_MAX) - ((float)UINT16_MAX / 2);
}

static double codec_direction_error(vec3_t a, vec3_t b)
{
    return 2 * atan2(vec_length(vec_sub(a, b)), vec_length(vec_add(a, b)));
}

static double codec_rotation_error(quat_t a, quat_t b)
{
    double plus = hypot(vec_length(vec_add(a.imaginary, b.imaginary)), (double)a.w + b.w);
    double minus = hypot(vec_length(vec_sub(a.imaginary, b.imaginary)), (double)a.w - b.w);
    return 4 * atan2(fmin(plus, minus), fmax(plus, minus));
}

static void codec_test_wire(void)
{
    static const struct {
        vec3_t vector;
        uint8_t bytes[DIRECTION_BYTES];
    } directions[] = {
        {.vector = {.x = 0, .y = 0, .z = 1}, .bytes = {0xff, 0xfd, 0x07}},
        {.vector = {.x = 0, .y = 0, .z = -1}, .bytes = {0xfe, 0xfb, 0x0f}},
        {.vector = {.x = 1, .y = 0, .z = 0}, .bytes = {0xfe, 0xff, 0x07}},
        {.vector = {.x = -1, .y = 0, .z = 0}, .bytes = {0x00, 0xfc, 0x07}},
        {.vector = {.x = 0, .y = 1, .z = 0}, .bytes = {0xff, 0xf9, 0x0f}},
    };
    for (size_t i = 0; i < sizeof(directions) / sizeof(directions[0]); i++) {
        uint8_t buf[DIRECTION_BYTES] = {0xff, 0xff, 0xff};
        packet_stream_t out = packet_writer(buf, sizeof(buf));
        vec3_t value = directions[i].vector;
        CHECK(packet_unit_vector(&out, &value) == PACKET_OK);
        CHECK(out.position == PACKET_UNIT_VECTOR_BITS);
        CHECK(memcmp(buf, directions[i].bytes, sizeof(buf)) == 0);
        packet_stream_t in = packet_reader(buf, sizeof(buf));
        CHECK(packet_unit_vector(&in, &value) == PACKET_OK);
        CHECK(vec_near(value, directions[i].vector, 0));
    }
}

static void codec_rotations(void)
{
    static const struct {
        quat_t rotation;
        uint8_t bytes[ROTATION_BYTES];
    } rotations[] = {
        {.rotation = {.imaginary = {.x = 0, .y = 0, .z = 0},
                      .w = 1}, .bytes = {0xff, 0xf7, 0xdf, 0x7f}},
        {.rotation = {.imaginary = {.x = 0.5f, .y = 0.5f, .z = -0.5f},
                      .w = 0.5f}, .bytes = {0xa0, 0x6d, 0x09, 0xda}},
        {.rotation = {.imaginary = {.x = 0.70710678f, .y = 0.70710678f, .z = 0},
                      .w = 0}, .bytes = {0xf8, 0xff, 0xdf, 0x7f}},
        {.rotation = {.imaginary = {.x = 0.70710678f, .y = 0, .z = -0.70710678f},
                      .w = 0}, .bytes = {0xfc, 0x07, 0xc0, 0x7f}},
    };
    for (size_t i = 0; i < sizeof(rotations) / sizeof(rotations[0]); i++) {
        uint8_t buf[ROTATION_BYTES] = {0};
        packet_stream_t out = packet_writer(buf, sizeof(buf));
        quat_t value = rotations[i].rotation;
        CHECK(packet_quaternion(&out, &value) == PACKET_OK);
        CHECK(out.position == PACKET_QUATERNION_BITS);
        CHECK(memcmp(buf, rotations[i].bytes, sizeof(buf)) == 0);
        packet_stream_t in = packet_reader(buf, sizeof(buf));
        CHECK(packet_quaternion(&in, &value) == PACKET_OK);
        CHECK(codec_rotation_error(value, rotations[i].rotation) < QUAT_ERROR_RAD);
    }
}

static bool codec_is_direction(uint32_t word)
{
    uint8_t buf[] = {(uint8_t)word, (uint8_t)(word >> PACKET_BYTE_BITS),
                     (uint8_t)(word >> PACKET_SHORT_BITS)};
    packet_stream_t in = packet_reader(buf, sizeof(buf));
    vec3_t value = {7, 8, 9};
    packet_status_t status = packet_unit_vector(&in, &value);
    if (status != PACKET_OK) {
        CHECK(status == PACKET_ERR_FORMAT);
        CHECK(in.position == 0 && value.x == 7 && value.y == 8 && value.z == 9);
        return false;
    }
    CHECK(fabsf(vec_dot(value, value) - 1) < 0.000001f);
    uint8_t copy[DIRECTION_BYTES] = {0};
    packet_stream_t out = packet_writer(copy, sizeof(copy));
    CHECK(packet_unit_vector(&out, &value) == PACKET_OK && memcmp(buf, copy, sizeof(buf)) == 0);
    return true;
}

static void codec_test_directions(void)
{
    uint32_t accepted = 0;
    for (uint32_t word = 0; word < VECTOR_CODES; word++) {
        if (codec_is_direction(word))
            accepted++;
    }
    /* 1023 usable codes per axis. Remove two folded edges and count the corner once. */
    CHECK(accepted == 1023 * 1023 - 4 * 511 + 1);
    printf("PASS all %u direction words, %u canonical\n", (unsigned)VECTOR_CODES, accepted);
}

static void codec_fields(packet_stream_t *stream, codec_pair_t *pair)
{
    uint32_t first = (1u << pair->prefix) - 1;
    uint32_t final = (1u << pair->suffix) - 1;
    uint32_t marker = stream->mode == PACKET_READ ? 0 : first;
    CHECK(packet_bits(stream, &marker, pair->prefix) == PACKET_OK && marker == first);
    CHECK(packet_unit_vector(stream, &pair->vector) == PACKET_OK);
    CHECK(packet_quaternion(stream, &pair->rotation) == PACKET_OK);
    marker = stream->mode == PACKET_READ ? 0 : final;
    CHECK(packet_bits(stream, &marker, pair->suffix) == PACKET_OK && marker == final);
}

static codec_pair_t codec_pair(uint32_t *seed, size_t index)
{
    double x = codec_component(seed);
    double y = codec_component(seed);
    double z = codec_component(seed);
    double w = codec_component(seed);
    double length = sqrt(x * x + y * y + z * z);
    double norm = sqrt(x * x + y * y + z * z + w * w);
    return (codec_pair_t){
        .vector = {(float)(x / length), (float)(y / length), (float)(z / length)},
        .rotation = {.imaginary = {(float)(x / norm), (float)(y / norm), (float)(z / norm)},
                     .w = (float)(w / norm)},
        .prefix = index % PACKET_BYTE_BITS,
        .suffix = (index / PACKET_BYTE_BITS) % PACKET_BYTE_BITS
    };
}

static void codec_round_trip(codec_results_t *results, codec_pair_t pair)
{
    uint8_t buf[MAX_PAIR_BYTES + 1] = {0};
    memset(buf, CANARY, sizeof(buf));
    packet_stream_t measure = packet_measure();
    packet_stream_t out = packet_writer(buf, MAX_PAIR_BYTES);
    codec_fields(&measure, &pair);
    codec_fields(&out, &pair);
    CHECK(out.position == measure.position);
    size_t width = PACKET_UNIT_VECTOR_BITS + PACKET_QUATERNION_BITS;
    CHECK(out.position == pair.prefix + width + pair.suffix);
    size_t bytes = (out.position + PACKET_BYTE_BITS - 1) / PACKET_BYTE_BITS;
    CHECK(buf[bytes] == CANARY);
    for (size_t j = 0; j < bytes; j++)
        results->digest = (results->digest ^ buf[j]) * FNV_PRIME;
    packet_stream_t in = packet_reader(buf, bytes);
    codec_pair_t decoded = {.prefix = pair.prefix, .suffix = pair.suffix};
    codec_fields(&in, &decoded);
    CHECK(in.position == out.position);
    quat_t q = decoded.rotation;
    CHECK(fabsf(vec_dot(q.imaginary, q.imaginary) + q.w * q.w - 1) < 0.000001f);
    double dv = codec_direction_error(pair.vector, decoded.vector);
    double dq = codec_rotation_error(pair.rotation, decoded.rotation);
    CHECK(dv < VECTOR_ERROR_RAD && dq < QUAT_ERROR_RAD);
    results->vector_max = fmax(results->vector_max, dv);
    results->rotation_max = fmax(results->rotation_max, dq);
    /* Both representatives of a rotation must transmit the exact same bits. */
    pair.rotation.imaginary = vec_scale(pair.rotation.imaginary, -1);
    pair.rotation.w = -pair.rotation.w;
    uint8_t other[MAX_PAIR_BYTES] = {0};
    packet_stream_t check = packet_writer(other, bytes);
    codec_fields(&check, &pair);
    CHECK(memcmp(buf, other, bytes) == 0);
}

static void codec_test_round_trip(void)
{
    uint32_t seed = 0x71a07;
    codec_results_t results = {.digest = FNV_OFFSET};
    for (size_t i = 0; i < SAMPLES; i++)
        codec_round_trip(&results, codec_pair(&seed, i));
    printf("PASS %u pairs, maximum direction %.8f rad, rotation %.8f rad\n",
           (unsigned)SAMPLES, results.vector_max, results.rotation_max);
    printf("Paired wire bytes FNV-1a %08x\n", (unsigned)results.digest);
}

static bool codec_is_rotation(uint32_t word)
{
    uint8_t buf[ROTATION_BYTES] = {0};
    packet_stream_t out = packet_writer(buf, sizeof(buf));
    CHECK(packet_bits(&out, &word, PACKET_QUATERNION_BITS) == PACKET_OK);
    packet_stream_t in = packet_reader(buf, sizeof(buf));
    quat_t q = {.imaginary = {1, 2, 3}, .w = 4};
    packet_status_t status = packet_quaternion(&in, &q);
    if (status != PACKET_OK) {
        CHECK(status == PACKET_ERR_FORMAT);
        CHECK(in.position == 0 && q.w == 4);
        CHECK(q.imaginary.x == 1 && q.imaginary.y == 2 && q.imaginary.z == 3);
        return false;
    }
    CHECK(in.position == PACKET_QUATERNION_BITS);
    float norm = vec_dot(q.imaginary, q.imaginary) + q.w * q.w;
    CHECK(fabsf(norm - 1) < 0.000001f);
    out = packet_writer(buf, sizeof(buf));
    CHECK(packet_quaternion(&out, &q) == PACKET_OK);
    in = packet_reader(buf, sizeof(buf));
    quat_t decoded = {0};
    CHECK(packet_quaternion(&in, &decoded) == PACKET_OK);
    CHECK(codec_rotation_error(q, decoded) < QUAT_ERROR_RAD);
    return true;
}

static void codec_test_rotation_words(void)
{
    uint32_t seed = 0xe530a;
    uint32_t accepted = 0;
    for (uint32_t i = 0; i < SAMPLES; i++) {
        uint32_t word = codec_draw(&seed);
        if (codec_is_rotation(word))
            accepted++;
    }
    CHECK(accepted > 0 && accepted < SAMPLES);
    printf("PASS %u arbitrary rotation words, %u accepted\n", (unsigned)SAMPLES, accepted);
}

static void codec_reject_word(uint32_t word)
{
    uint8_t buf[ROTATION_BYTES] = {0};
    packet_stream_t out = packet_writer(buf, sizeof(buf));
    CHECK(packet_bits(&out, &word, PACKET_WORD_BITS) == PACKET_OK);
    packet_stream_t in = packet_reader(buf, sizeof(buf));
    quat_t value = {.imaginary = {7, 8, 9}, .w = 10};
    CHECK(packet_quaternion(&in, &value) == PACKET_ERR_FORMAT && in.position == 0);
    CHECK(value.imaginary.x == 7 && value.imaginary.y == 8 && value.imaginary.z == 9);
    CHECK(value.w == 10);
}

static void codec_reject_component(float component)
{
    vec3_t v = {0, component, 0};
    quat_t q = {.w = component};
    packet_stream_t measure = packet_measure();
    CHECK(packet_unit_vector(&measure, &v) == PACKET_ERR_RANGE);
    CHECK(packet_quaternion(&measure, &q) == PACKET_ERR_RANGE);
    CHECK(measure.position == 0);
    uint8_t data[4] = {1, 2, 3, 4};
    packet_stream_t writer = packet_writer(data, sizeof(data));
    CHECK(packet_unit_vector(&writer, &v) == PACKET_ERR_RANGE);
    CHECK(packet_quaternion(&writer, &q) == PACKET_ERR_RANGE);
    CHECK(writer.position == 0 && memcmp(data, "\1\2\3\4", 4) == 0);
}

static void codec_test_malformed(void)
{
    /* All three retained components are too large to be the three smallest, even though
     * their squared lengths sum to less than one. Also check invalid bins independently. */
    codec_reject_word(3u | (911u << 2) | (911u << 12) | (911u << 22));
    codec_reject_word(0);
    for (uint32_t shift = INDEX_BITS; shift < PACKET_WORD_BITS; shift += AXIS_BITS)
        codec_reject_word(UINT32_C(0x7fdff7ff) | (1023u << shift));
    float invalid[] = {0, 0.5f, 2, FLT_MAX, NAN, INFINITY, -INFINITY};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        codec_reject_component(invalid[i]);
    }
    packet_stream_t bad = packet_reader(NULL, 4);
    quat_t q = quat_identity();
    vec3_t v = vec_up();
    CHECK(packet_unit_vector(&bad, &v) == PACKET_ERR_ARG);
    CHECK(packet_quaternion(&bad, &q) == PACKET_ERR_ARG);
    bad = packet_writer(NULL, 4);
    CHECK(packet_unit_vector(&bad, &v) == PACKET_ERR_ARG);
    CHECK(packet_quaternion(&bad, &q) == PACKET_ERR_ARG);
    bad = packet_measure();
    bad.position = SIZE_MAX - 1;
    CHECK(packet_unit_vector(&bad, &v) == PACKET_ERR_SPACE);
    CHECK(packet_quaternion(&bad, &q) == PACKET_ERR_SPACE);
    bad = (packet_stream_t){.mode = (packet_mode_t)99, .limit = PACKET_WORD_BITS};
    CHECK(packet_unit_vector(&bad, &v) == PACKET_ERR_ARG);
    CHECK(packet_quaternion(&bad, &q) == PACKET_ERR_ARG);
    CHECK(packet_unit_vector(NULL, &v) == PACKET_ERR_ARG);
    CHECK(packet_quaternion(NULL, &q) == PACKET_ERR_ARG);
    CHECK(packet_unit_vector(&bad, NULL) == PACKET_ERR_ARG);
    CHECK(packet_quaternion(&bad, NULL) == PACKET_ERR_ARG);
}

static void codec_cut(const uint8_t *full, size_t prefix, size_t limit, bool rotation)
{
    size_t bytes = (limit + PACKET_BYTE_BITS - 1) / PACKET_BYTE_BITS;
    /* Keep the truncated input against the array boundary under ASan. */
    uint8_t bounded[MAX_DIRECTION_BYTES] = {0};
    uint8_t *start = bounded + sizeof(bounded) - bytes;
    if (bytes)
        memcpy(start, full, bytes);
    packet_stream_t in = packet_reader(start, bytes);
    in.limit = limit;
    in.position = prefix;
    quat_t a = {.imaginary = {1, 2, 3}, .w = 4};
    vec3_t b = {5, 6, 7};
    packet_status_t read = rotation ? packet_quaternion(&in, &a) : packet_unit_vector(&in, &b);
    CHECK(read == PACKET_ERR_FORMAT);
    CHECK(in.position == prefix && a.w == 4 && b.y == 6);
    uint8_t copy[MAX_DIRECTION_BYTES] = {0};
    memcpy(copy, full, sizeof(copy));
    copy[limit / PACKET_BYTE_BITS] ^= UINT8_MAX;
    uint8_t original[MAX_DIRECTION_BYTES] = {0};
    memcpy(original, copy, sizeof(copy));
    packet_stream_t out = packet_writer(copy, sizeof(copy));
    out.limit = limit;
    out.position = prefix;
    quat_t q = quat_identity();
    vec3_t v = vec_up();
    packet_status_t write = rotation ? packet_quaternion(&out, &q) : packet_unit_vector(&out, &v);
    CHECK(write == PACKET_ERR_SPACE);
    CHECK(out.position == prefix && memcmp(original, copy, sizeof(copy)) == 0);
}

static void codec_cuts(size_t prefix, bool rotation)
{
    size_t width = rotation ? PACKET_QUATERNION_BITS : PACKET_UNIT_VECTOR_BITS;
    uint8_t full[MAX_DIRECTION_BYTES] = {0};
    uint32_t marker = (1u << prefix) - 1;
    vec3_t v = vec_up();
    quat_t q = quat_identity();
    packet_stream_t out = packet_writer(full, sizeof(full));
    CHECK(packet_bits(&out, &marker, prefix) == PACKET_OK);
    packet_status_t status = rotation ? packet_quaternion(&out, &q) : packet_unit_vector(&out, &v);
    CHECK(status == PACKET_OK);
    for (size_t cut = 0; cut < width; cut++)
        codec_cut(full, prefix, prefix + cut, rotation);
}

static void codec_test_truncation(void)
{
    for (size_t prefix = 0; prefix < PACKET_BYTE_BITS; prefix++) {
        codec_cuts(prefix, false);
        codec_cuts(prefix, true);
    }
    puts("PASS 416 bit truncations on read and write");
}

static void codec_test_budget_edges(void)
{
    packet_budget_t budget = {0};
    packet_plan_t plan = {.bits = 9};
    CHECK(packet_budget_init(&budget, 0, 1) == PACKET_ERR_ARG);
    CHECK(packet_budget_init(&budget, 1, 0) == PACKET_ERR_ARG);
    CHECK(packet_budget_charge(&budget, 0, 1) == PACKET_ERR_ARG);
    CHECK(packet_budget_init(&budget, 10, 15) == PACKET_OK);
    packet_cost_t costs[] = {
        {.bits = 48, .priority = 3}, {.bits = 24, .priority = 4},
        {.bits = SIZE_MAX, .priority = 5}, {.bits = 32, .priority = 3}, {.bits = 17, .priority = 1}
    };
    packet_offer_t offer = {
        .items = costs, .count = sizeof(costs) / sizeof(costs[0]), .fixed_bits = 24
    };
    /* 56 bits left after fixed data. Take 24 then skip 48 and take 32. */
    CHECK(packet_budget_plan(&budget, &plan, 999, offer) == PACKET_OK);
    CHECK(plan.selected == 10 && plan.bits == 80 && plan.bytes == 10);
    CHECK(packet_budget_charge(&budget, 999, plan.bytes) == PACKET_OK);
    CHECK(packet_budget_charge(&budget, 999, plan.bytes) == PACKET_FULL);
    CHECK(packet_budget_plan(&budget, &plan, 1000, offer) == PACKET_FULL);
    CHECK(plan.selected == 10 && plan.bytes == 10);
    CHECK(packet_budget_charge(&budget, 1000, 5) == PACKET_OK);
    CHECK(packet_budget_charge(&budget, 1998, 1) == PACKET_FULL);
    CHECK(packet_budget_charge(&budget, 1999, 10) == PACKET_OK);
    CHECK(packet_budget_charge(&budget, 2000, 5) == PACKET_OK);
    CHECK(packet_budget_charge(&budget, 1999, 1) == PACKET_ERR_TIME);
    CHECK(packet_budget_charge(&budget, 2000, 0) == PACKET_ERR_ARG);
    CHECK(packet_budget_charge(&budget, 4000, 11) == PACKET_FULL);
    CHECK(packet_budget_charge(&budget, 2000, 1) == PACKET_FULL);
    codec_limits(&budget, costs);
}

static void codec_limits(packet_budget_t *budget, packet_cost_t *costs)
{
    packet_plan_t plan = {0};
    packet_offer_t offer = {0};
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_ERR_ARG);
    offer.fixed_bits = 17;
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_OK && plan.bytes == 3);
    offer.fixed_bits = 1;
    offer.count = 1;
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_ERR_ARG);
    offer.items = costs;
    offer.count = PACKET_BUDGET_ITEMS + 1;
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_ERR_ARG);
    costs[0].bits = 0;
    offer.count = 1;
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_ERR_ARG);
    packet_cost_t tiny[PACKET_BUDGET_ITEMS] = {0};
    for (size_t i = 0; i < PACKET_BUDGET_ITEMS; i++)
        tiny[i] = (packet_cost_t){.bits = 1, .priority = 1};
    offer = (packet_offer_t){.items = tiny, .count = PACKET_BUDGET_ITEMS, .fixed_bits = 16};
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_OK);
    CHECK(plan.selected == UINT64_MAX && plan.bytes == 10);
    offer.fixed_bits = 79;
    CHECK(packet_budget_plan(budget, &plan, 3000, offer) == PACKET_OK);
    CHECK(plan.selected == 1 && plan.bytes == 10);
    CHECK(packet_budget_init(budget, UINT32_MAX, UINT32_MAX) == PACKET_OK);
    CHECK(packet_budget_charge(budget, UINT64_MAX - 1000, UINT32_MAX) == PACKET_OK);
    CHECK(packet_budget_charge(budget, UINT64_MAX - 1, 1) == PACKET_FULL);
    CHECK(packet_budget_charge(budget, UINT64_MAX, UINT32_MAX) == PACKET_OK);
    CHECK(packet_budget_charge(budget, UINT64_MAX, 1) == PACKET_FULL);
}

static void codec_priority(packet_plan_t *plan, const packet_cost_t *items,
                           size_t capacity, uint8_t priority)
{
    for (size_t i = 0; i < PACKET_BUDGET_ITEMS; i++) {
        if (items[i].priority == priority && plan->bits + items[i].bits <= capacity) {
            plan->selected |= UINT64_C(1) << i;
            plan->bits += items[i].bits;
        }
    }
}

static void codec_plan(uint32_t *seed, const packet_budget_t *budget,
                       uint64_t now, size_t available)
{
    packet_cost_t items[PACKET_BUDGET_ITEMS] = {0};
    for (size_t i = 0; i < PACKET_BUDGET_ITEMS; i++) {
        items[i].bits = 1 + codec_draw(seed) % ITEM_MAX_BITS;
        items[i].priority = (uint8_t)(codec_draw(seed) % PRIORITIES);
    }
    packet_offer_t offer = {
        .items = items, .count = PACKET_BUDGET_ITEMS,
        .fixed_bits = codec_draw(seed) % MAX_FIXED_BITS
    };
    packet_plan_t expected = {.bits = offer.fixed_bits};
    for (uint8_t p = PRIORITIES; p > 0; p--)
        codec_priority(&expected, items, available * PACKET_BYTE_BITS, (uint8_t)(p - 1));
    packet_plan_t plan = {0};
    packet_status_t status = packet_budget_plan(budget, &plan, now, offer);
    CHECK(status == (expected.selected ? PACKET_OK : PACKET_FULL));
    if (expected.selected) {
        CHECK(plan.selected == expected.selected && plan.bits == expected.bits);
        CHECK(plan.bytes == (expected.bits + PACKET_BYTE_BITS - 1) / PACKET_BYTE_BITS);
    }
}

static size_t codec_available(size_t trial, uint64_t now)
{
    size_t used = 0;
    for (size_t j = trial; j && now - timestamps[j - 1] < PACKET_BUDGET_MS; j--)
        used += sizes[j - 1];
    CHECK(used <= RATE_LIMIT);
    size_t available = RATE_LIMIT - used;
    return available > PACKET_LIMIT ? PACKET_LIMIT : available;
}

static void codec_test_ledger(void)
{
    uint32_t seed = 4231;
    uint64_t now = UINT32_MAX - PACKET_BUDGET_MS;
    packet_budget_t budget = {0};
    CHECK(packet_budget_init(&budget, PACKET_LIMIT, RATE_LIMIT) == PACKET_OK);
    uint32_t accepted = 0;
    for (size_t trial = 0; trial < TRIALS; trial++) {
        now += codec_draw(&seed) % MAX_STEP_MS;
        size_t available = codec_available(trial, now);
        codec_plan(&seed, &budget, now, available);
        size_t request = 1 + codec_draw(&seed) % MAX_CHARGE;
        packet_status_t charged = packet_budget_charge(&budget, now, request);
        CHECK(charged == (request <= available ? PACKET_OK : PACKET_FULL));
        timestamps[trial] = now;
        sizes[trial] = charged == PACKET_OK ? request : 0;
        if (charged == PACKET_OK)
            accepted++;
    }
    CHECK(accepted > 0 && accepted < TRIALS);
    printf("PASS %u plans and charges against independent ledger, %u sent\n",
           (unsigned)TRIALS, (unsigned)accepted);
}

static void codec_send(packet_budget_t *budget, packet_test_endpoint_t end,
                       packet_plan_t plan, uint16_t sequence)
{
    vec3_t vector = vec_up();
    quat_t rotation = quat_identity();
    packet_message_t message = {.sequence = sequence};
    packet_stream_t payload = packet_writer(message.data, sizeof(message.data));
    uint32_t mask = (uint32_t)plan.selected;
    CHECK(packet_bits(&payload, &mask, LINK_MASK_BITS) == PACKET_OK);
    if (mask & 1u)
        CHECK(packet_unit_vector(&payload, &vector) == PACKET_OK);
    CHECK(packet_quaternion(&payload, &rotation) == PACKET_OK);
    message.size = (uint16_t)((payload.position + PACKET_BYTE_BITS - 1) / PACKET_BYTE_BITS);
    uint8_t wire[PACKET_BYTES] = {0};
    packet_stream_t out = packet_writer(wire, sizeof(wire));
    packet_ack_t ack = {0};
    CHECK(packet_frame(&out, &message, &ack, ID) == PACKET_OK);
    CHECK(out.position == plan.bytes * PACKET_BYTE_BITS);
    CHECK(packet_budget_charge(budget, 0, plan.bytes) == PACKET_OK);
    CHECK(net_send(end.net, end.peer, wire, plan.bytes) == NET_OK);
}

static void codec_receive(net_t *net, packet_plan_t plan, uint16_t sequence)
{
    net_event_t event = {0};
    CHECK(net_poll(net, &event) == NET_OK && event.kind == NET_DATAGRAM);
    CHECK(event.size == (sequence == 0 ? 28u : 26u));
    packet_stream_t in = packet_reader(event.bytes, event.size);
    packet_message_t received = {0};
    packet_ack_t ack = {0};
    CHECK(packet_frame(&in, &received, &ack, ID) == PACKET_OK && received.sequence == sequence);
    packet_stream_t data = packet_reader(received.data, received.size);
    uint32_t fields = 0;
    CHECK(packet_bits(&data, &fields, LINK_MASK_BITS) == PACKET_OK && fields == plan.selected);
    vec3_t decoded = {0};
    if (fields & 1u) {
        CHECK(packet_unit_vector(&data, &decoded) == PACKET_OK);
        CHECK(vec_near(vec_up(), decoded, 0));
    }
    quat_t q = {0};
    CHECK(packet_quaternion(&data, &q) == PACKET_OK);
    CHECK(codec_rotation_error(q, quat_identity()) < QUAT_ERROR_RAD);
    CHECK(data.position + PACKET_HEADER_BYTES * PACKET_BYTE_BITS == plan.bits);
}

static void codec_test_link(void)
{
    net_loop_config_t config = {.seed = LINK_SEED};
    packet_test_endpoint_t ends[TEST_SIDES] = {0};
    packet_test_open(ends, &config);
    packet_budget_t budget = {0};
    CHECK(packet_budget_init(&budget, LINK_MAX_BYTES, LINK_SECOND_BYTES) == PACKET_OK);
    vec3_t vector = vec_up();
    quat_t rotation = quat_identity();
    packet_stream_t direction = packet_measure();
    packet_stream_t orientation = packet_measure();
    CHECK(packet_unit_vector(&direction, &vector) == PACKET_OK);
    CHECK(packet_quaternion(&orientation, &rotation) == PACKET_OK);
    packet_cost_t items[LINK_FIELDS] = {
        {.bits = direction.position, .priority = 1}, {.bits = orientation.position, .priority = 2}
    };
    packet_offer_t offer = {
        .items = items, .count = LINK_FIELDS,
        .fixed_bits = PACKET_HEADER_BYTES * PACKET_BYTE_BITS + LINK_MASK_BITS
    };
    packet_plan_t plan = {0};
    for (uint16_t sequence = 0; sequence < LINK_FRAMES; sequence++) {
        CHECK(packet_budget_plan(&budget, &plan, 0, offer) == PACKET_OK);
        CHECK(plan.selected == (sequence == 0 ? 3u : 2u));
        codec_send(&budget, ends[TEST_CLIENT], plan, sequence);
        codec_receive(ends[TEST_SERVER].net, plan, sequence);
    }
    CHECK(packet_budget_plan(&budget, &plan, PACKET_BUDGET_MS - 1, offer) == PACKET_FULL);
    CHECK(packet_budget_plan(&budget, &plan, PACKET_BUDGET_MS, offer) == PACKET_OK);
    net_destroy(ends[TEST_CLIENT].net);
    net_destroy(ends[TEST_SERVER].net);
    puts("PASS loopback, 28 + 26 bytes, exact 54-byte rolling limit");
}
