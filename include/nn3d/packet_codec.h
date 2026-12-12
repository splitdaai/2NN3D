#ifndef NN_PACKET_CODEC_H
#define NN_PACKET_CODEC_H

#include "nn3d/packet.h"
#include "nn3d/quat.h"

enum {
    PACKET_UNIT_VECTOR_BITS = 20,
    PACKET_QUATERNION_BITS = 32,
    PACKET_BUDGET_ITEMS = 64,
    PACKET_BUDGET_MS = 1000
};

/* Caller-owned per-peer accounting. Each millisecond bucket combines all packets sent
 * in that millisecond. Treat these fields as private after initialization. */
typedef struct {
    uint64_t last_ms;
    uint32_t packet_bytes;
    uint32_t second_bytes;
    uint32_t used;
    uint32_t spent[PACKET_BUDGET_MS];
} packet_budget_t;

typedef struct {
    size_t bits; /* Position from measuring this item, including its presence/length fields. */
    uint8_t priority;
} packet_cost_t;

typedef struct {
    uint64_t selected; /* Bit i selects input item i. */
    size_t bits;
    size_t bytes;
} packet_plan_t;

/* Borrow costs during one call. fixed_bits includes mandatory fields and headers. */
typedef struct {
    const packet_cost_t *items;
    size_t count;
    size_t fixed_bits;
} packet_offer_t;

/* Pass a packet_measure, packet_writer or packet_reader stream. Measure and write require
 * finite unit input with squared length within 0.0001 of one. All starting bit offsets work.
 * Failure preserves the cursor, the destination value and the backing buffer. */

/* Two signed ten-bit octahedral coordinates. Direction error below 0.0043 radians. */
packet_status_t packet_unit_vector(packet_stream_t *stream, vec3_t *value);

/* Smallest three. Omit the largest absolute component (first tie in X,Y,Z,W order).
 * The decoded sign may flip. Rotation error is below 0.005 radians. */
packet_status_t packet_quaternion(packet_stream_t *stream, quat_t *value);

/* Both byte limits must be positive. No heap or clock dependencies. */
packet_status_t packet_budget_init(packet_budget_t *budget, uint32_t packet_bytes,
                                   uint32_t second_bytes);

/* Read-only plan for at most PACKET_BUDGET_ITEMS positive costs. Reserve fixed_bits for
 * headers and other mandatory data. Take higher priorities first, then earlier input indices.
 * Skip items that do not fit. Pack the selected items contiguously, rounding only the final
 * bit count up to bytes. Use count zero for a mandatory-only frame. PACKET_FULL means the
 * mandatory data or every offered item failed to fit. Failure leaves out unchanged. */
packet_status_t packet_budget_plan(const packet_budget_t *budget, packet_plan_t *out,
                                   uint64_t now_ms, packet_offer_t offer);

/* Before sending, charge the actual nonzero wire size including headers and any padding.
 * Charge each retry separately. Enforces both limits again, including any intervening sends.
 * The rolling window is (now_ms - 1000, now_ms]. Timestamps must not precede the last
 * successful charge. A failed charge spends nothing. */
packet_status_t packet_budget_charge(packet_budget_t *budget, uint64_t now_ms, size_t bytes);

#endif
