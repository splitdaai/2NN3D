/* Allocation-free, independent channels. The caller supplies transport and monotonic time. */
#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/packet.h"
#include "packet_stream.h"

enum {
    SEQUENCE_HALF = 32768,
    ACK_SPAN = PACKET_ACK_BITS + 1,
    VAR_BITS = 7,
    VAR_MORE = 128,
    VAR_LAST = 28,
    MAX_PRECISION = 24
};
static const double SAMPLE_WEIGHT = 0.125;
static const double ROUND_HALF = 0.5;
_Static_assert(PACKET_WINDOW <= PACKET_ACK_BITS, "Every pending message must fit the ack map");
_Static_assert((PACKET_WINDOW & (PACKET_WINDOW - 1)) == 0, "Ring must divide sequence space");

/* Propagate the first field error. No function using this macro acquires resources. */
#define PACKET_TRY(call)                            \
    do {                                            \
        packet_status_t packet_status_ = (call);    \
        if (packet_status_ != PACKET_OK)            \
            return packet_status_;                  \
    } while (0)

/* Classify datagrams that left the feedback window. */
static void packet_retire(packet_loss_t *loss, size_t retired);

/* Convert a byte capacity to bits without wrapping. */
static size_t packet_capacity(size_t bytes);

/* Transfer a whole number of bytes in little-endian order, even from an odd address. */
static void packet_bytes(const packet_stream_t *stream, uint32_t *value, size_t count);

/* Append the next fragment to a partially written byte or start a new one. */
static void packet_part(uint8_t *byte, size_t offset, uint32_t value);

/* Move a validated field in chunks ending on the next byte boundary. */
static void packet_unaligned(const packet_stream_t *stream, uint32_t *value, size_t width);

/* Encode the low seven bits with the continuation bit. */
static uint32_t packet_group(uint32_t remaining);

/* Check or emit an identity field before accepting a frame. */
static packet_status_t packet_constant(packet_stream_t *stream, uint32_t expected, size_t width);

/* Require canonical zero fields in the absence of acknowledgements. */
static packet_status_t packet_receipts(packet_stream_t *stream, packet_ack_t *ack);

/* Select an unsent slot or one whose retry interval has elapsed. */
static bool packet_is_due(const packet_slot_t *slot, uint64_t now_ms, uint32_t retry_ms);

/* Record the first send separately from a retry for RTT sampling. */
static void packet_sent(packet_slot_t *slot, packet_message_t *out, uint64_t now_ms);

/* Only sample an unambiguous first-attempt RTT. */
static void packet_sample(packet_tx_t *tx, const packet_slot_t *slot, uint64_t now_ms);

bool packet_is_newer(uint16_t a, uint16_t b)
{
    uint16_t delta = (uint16_t)(a - b);
    return delta != 0 && delta < SEQUENCE_HALF;
}

bool packet_is_acked(const packet_ack_t *ack, uint16_t sequence)
{
    if (ack == NULL || !ack->valid)
        return false;
    uint16_t age = (uint16_t)(ack->latest - sequence);
    return age == 0 || (age <= PACKET_ACK_BITS && (ack->bits & (UINT32_C(1) << (age - 1))));
}

bool packet_record(packet_ack_t *ack, uint16_t sequence)
{
    if (ack == NULL)
        return false;
    if (!ack->valid) {
        *ack = (packet_ack_t){.valid = true, .latest = sequence};
        return true;
    }
    if (packet_is_newer(sequence, ack->latest)) {
        uint16_t delta = (uint16_t)(sequence - ack->latest);
        ack->bits = delta < PACKET_ACK_BITS ? ack->bits << delta : 0;
        if (delta <= PACKET_ACK_BITS)
            ack->bits |= UINT32_C(1) << (delta - 1);
        ack->latest = sequence;
        return true;
    }
    uint16_t age = (uint16_t)(ack->latest - sequence);
    if (age == 0 || age > PACKET_ACK_BITS || packet_is_acked(ack, sequence))
        return false;
    ack->bits |= UINT32_C(1) << (age - 1);
    return true;
}

bool packet_loss_update(packet_loss_t *loss, const packet_ack_t *ack, uint16_t next)
{
    if (loss == NULL || ack == NULL || !ack->valid || loss->span > ACK_SPAN)
        return false;
    size_t pending = (uint16_t)(next - loss->first);
    size_t offset = (uint16_t)(ack->latest - loss->first);
    if (pending >= SEQUENCE_HALF || offset >= pending || pending < loss->span)
        return false;

    /* Bit zero represents the newest receipt. Merge late acks without rewinding. */
    uint64_t incoming = ((uint64_t)ack->bits << 1) | 1;
    size_t extent = offset + 1;
    size_t span = loss->span;
    if (extent > span) {
        size_t advance = extent - span;
        if (extent > ACK_SPAN)
            packet_retire(loss, extent - ACK_SPAN);
        loss->receipts = advance < ACK_SPAN ? loss->receipts << advance : 0;
        loss->span = extent < ACK_SPAN ? (uint16_t)extent : ACK_SPAN;
    } else {
        incoming <<= span - extent;
    }
    uint64_t mask = (UINT64_C(1) << loss->span) - 1;
    loss->receipts = (loss->receipts | incoming) & mask;
    return true;
}

double packet_loss_fraction(const packet_loss_t *loss)
{
    if (loss == NULL || loss->evaluated == 0)
        return 0.0;
    return (double)loss->missed / (double)loss->evaluated;
}

packet_stream_t packet_measure(void)
{
    return (packet_stream_t){.mode = PACKET_MEASURE, .limit = SIZE_MAX};
}

packet_stream_t packet_writer(uint8_t *output, size_t limit)
{
    return (packet_stream_t){.mode = PACKET_WRITE, .output = output,
                             .limit = packet_capacity(limit)};
}

packet_stream_t packet_reader(const uint8_t *input, size_t limit)
{
    return (packet_stream_t){.mode = PACKET_READ, .input = input,
                             .limit = packet_capacity(limit)};
}

packet_status_t packet_bits(packet_stream_t *stream, uint32_t *value, size_t width)
{
    if (!packet_is_valid_stream(stream) || value == NULL || width > PACKET_WORD_BITS)
        return PACKET_ERR_ARG;
    if (width > stream->limit - stream->position)
        return stream->mode == PACKET_READ ? PACKET_ERR_FORMAT : PACKET_ERR_SPACE;
    if (stream->mode != PACKET_READ && width < PACKET_WORD_BITS && (*value >> width) != 0)
        return PACKET_ERR_RANGE;

    bool aligned = stream->position % PACKET_BYTE_BITS == 0 && width % PACKET_BYTE_BITS == 0;
    if (stream->mode != PACKET_MEASURE) {
        if (aligned)
            packet_bytes(stream, value, width / PACKET_BYTE_BITS);
        else
            packet_unaligned(stream, value, width);
    }
    stream->position += width;
    return PACKET_OK;
}

packet_status_t packet_range(packet_stream_t *stream, uint32_t *value, uint32_t minimum,
                              uint32_t maximum)
{
    if (stream == NULL || value == NULL || minimum > maximum)
        return PACKET_ERR_ARG;
    uint32_t span = maximum - minimum;
    size_t width = 0;
    for (uint32_t bits = span; bits != 0; bits >>= 1)
        width++;
    uint32_t code = 0;
    if (stream->mode != PACKET_READ) {
        if (*value < minimum || *value > maximum)
            return PACKET_ERR_RANGE;
        code = *value - minimum;
    }
    PACKET_TRY(packet_bits(stream, &code, width));
    if (code > span)
        return PACKET_ERR_FORMAT;
    if (stream->mode == PACKET_READ)
        *value = code + minimum;
    return PACKET_OK;
}

packet_status_t packet_varuint(packet_stream_t *stream, uint32_t *value)
{
    if (stream == NULL || value == NULL)
        return PACKET_ERR_ARG;
    uint32_t result = 0;
    for (size_t shift = 0; shift <= VAR_LAST; shift += VAR_BITS) {
        uint32_t byte = stream->mode == PACKET_READ ? 0 : packet_group(*value >> shift);
        PACKET_TRY(packet_bits(stream, &byte, PACKET_BYTE_BITS));
        if (byte > (UINT32_MAX >> shift) || (shift != 0 && byte == 0))
            return PACKET_ERR_FORMAT;
        result |= (byte & (VAR_MORE - 1)) << shift;
        if (byte < VAR_MORE)
            break;
    }
    if (stream->mode == PACKET_READ)
        *value = result;
    return PACKET_OK;
}

packet_status_t packet_quantize(packet_stream_t *stream, float *value,
                                 packet_quantization_t field)
{
    float low = field.low;
    float high = field.high;
    size_t width = field.width;
    if (stream == NULL || value == NULL || !isfinite(low) || !isfinite(high) || low >= high ||
        width == 0 || width > MAX_PRECISION)
        return PACKET_ERR_ARG;
    uint32_t maximum = (UINT32_C(1) << width) - 1;
    double span = (double)high - low;
    uint32_t code = 0;
    if (stream->mode != PACKET_READ) {
        if (!isfinite(*value) || *value < low || *value > high)
            return PACKET_ERR_RANGE;
        code = (uint32_t)((((double)*value - low) / span) * maximum + ROUND_HALF);
    }
    PACKET_TRY(packet_bits(stream, &code, width));
    if (stream->mode == PACKET_READ)
        *value = code == maximum ? high : (float)(low + span * code / maximum);
    return PACKET_OK;
}

packet_status_t packet_frame(packet_stream_t *stream, packet_message_t *message,
                              packet_ack_t *ack, packet_identity_t identity)
{
    if (stream == NULL || message == NULL || ack == NULL || stream->position != 0)
        return PACKET_ERR_ARG;
    bool reading = stream->mode == PACKET_READ;
    uint32_t sequence = reading ? 0 : message->sequence;
    uint32_t size = reading ? 0 : message->size;
    packet_ack_t receipts = reading ? (packet_ack_t){0} : *ack;
    PACKET_TRY(packet_constant(stream, identity.protocol, PACKET_WORD_BITS));
    PACKET_TRY(packet_constant(stream, identity.version, PACKET_SHORT_BITS));
    PACKET_TRY(packet_constant(stream, identity.salt, PACKET_WORD_BITS));
    PACKET_TRY(packet_bits(stream, &sequence, PACKET_SHORT_BITS));
    PACKET_TRY(packet_receipts(stream, &receipts));
    PACKET_TRY(packet_bits(stream, &size, PACKET_SHORT_BITS));
    if (size > PACKET_PAYLOAD)
        return reading ? PACKET_ERR_FORMAT : PACKET_ERR_RANGE;
    size_t payload = size * PACKET_BYTE_BITS;
    size_t remaining = stream->limit - stream->position;
    if (reading && payload != remaining)
        return PACKET_ERR_FORMAT;
    if (payload > remaining)
        return PACKET_ERR_SPACE;
    if (reading) {
        message->sequence = (uint16_t)sequence;
        message->size = (uint16_t)size;
        *ack = receipts;
        memcpy(message->data, stream->input + PACKET_HEADER_BYTES, size);
    } else if (stream->mode == PACKET_WRITE) {
        memcpy(stream->output + PACKET_HEADER_BYTES, message->data, size);
    }
    stream->position += payload;
    return PACKET_OK;
}

packet_status_t packet_enqueue(packet_tx_t *tx, const uint8_t *data, size_t size)
{
    if (tx == NULL || data == NULL || size == 0 || size > PACKET_PAYLOAD)
        return PACKET_ERR_ARG;
    if ((uint16_t)(tx->next - tx->first) >= PACKET_WINDOW)
        return PACKET_FULL;
    packet_slot_t *slot = &tx->slots[tx->next % PACKET_WINDOW];
    slot->pending = true;
    slot->sent = false;
    slot->retried = false;
    slot->message.sequence = tx->next++;
    slot->message.size = (uint16_t)size;
    memcpy(slot->message.data, data, size);
    return PACKET_OK;
}

bool packet_due(packet_tx_t *tx, packet_message_t *out, uint64_t now_ms, uint32_t retry_ms)
{
    if (tx == NULL || out == NULL || retry_ms == 0)
        return false;
    uint16_t count = (uint16_t)(tx->next - tx->first);
    uint16_t sequence = (uint16_t)(tx->first + tx->cursor);
    for (uint16_t checked = 0; checked < count; checked++) {
        if (sequence == tx->next)
            sequence = tx->first;
        packet_slot_t *slot = &tx->slots[sequence % PACKET_WINDOW];
        sequence++;
        if (!packet_is_due(slot, now_ms, retry_ms))
            continue;
        packet_sent(slot, out, now_ms);
        tx->cursor = sequence == tx->next ? 0 : (uint16_t)(sequence - tx->first);
        return true;
    }
    /* A fully drained batch starts the next pass at the oldest outstanding message. */
    tx->cursor = 0;
    return false;
}

size_t packet_confirm(packet_tx_t *tx, const packet_ack_t *ack, uint64_t now_ms)
{
    if (tx == NULL || ack == NULL || !ack->valid ||
        (uint16_t)(ack->latest - tx->first) >= (uint16_t)(tx->next - tx->first) ||
        !tx->slots[ack->latest % PACKET_WINDOW].sent)
        return 0;
    size_t confirmed = 0;
    for (uint16_t sequence = tx->first; sequence != tx->next; sequence++) {
        packet_slot_t *slot = &tx->slots[sequence % PACKET_WINDOW];
        if (slot->pending && slot->sent && now_ms >= slot->sent_ms &&
            packet_is_acked(ack, sequence)) {
            slot->pending = false;
            packet_sample(tx, slot, now_ms);
            confirmed++;
        }
    }
    while (tx->first != tx->next && !tx->slots[tx->first % PACKET_WINDOW].pending) {
        tx->first++;
        if (tx->cursor != 0)
            tx->cursor--;
    }
    /* A later receipt with an earlier gap should put its retry first when due. */
    if (confirmed && (uint16_t)(ack->latest - tx->first) < (uint16_t)(tx->next - tx->first))
        tx->cursor = 0;
    return confirmed;
}

bool packet_accept(packet_rx_t *rx, const packet_message_t *message)
{
    if (rx == NULL || message == NULL || !message->size || message->size > PACKET_PAYLOAD ||
        (uint16_t)(message->sequence - rx->next) >= PACKET_WINDOW)
        return false;
    packet_message_t *slot = &rx->slots[message->sequence % PACKET_WINDOW];
    if (slot->size)
        return false;
    bool fresh = packet_record(&rx->ack, message->sequence);
    if (!fresh)
        return false;
    *slot = *message;
    return true;
}

bool packet_pop(packet_rx_t *rx, packet_message_t *out)
{
    if (rx == NULL || out == NULL)
        return false;
    packet_message_t *slot = &rx->slots[rx->next % PACKET_WINDOW];
    if (!slot->size)
        return false;
    *out = *slot;
    slot->size = 0;
    rx->next++;
    return true;
}

bool packet_is_valid_stream(const packet_stream_t *stream)
{
    if (stream == NULL || stream->position > stream->limit)
        return false;
    if (stream->mode == PACKET_READ)
        return stream->input != NULL;
    if (stream->mode == PACKET_WRITE)
        return stream->output != NULL;
    return stream->mode == PACKET_MEASURE;
}

static void packet_retire(packet_loss_t *loss, size_t retired)
{
    assert(loss != NULL && retired > 0 && retired < SEQUENCE_HALF);
    size_t retained = retired < loss->span ? loss->span - retired : 0;
    uint64_t arrived = loss->receipts >> retained;
    loss->evaluated += retired;
    loss->missed += retired;
    for (size_t i = 0; i < ACK_SPAN && arrived != 0; ++i) {
        --loss->missed;
        arrived &= arrived - 1;
    }
    loss->first = (uint16_t)(loss->first + retired);
}

static size_t packet_capacity(size_t bytes)
{
    return bytes <= SIZE_MAX / PACKET_BYTE_BITS ? bytes * PACKET_BYTE_BITS : 0;
}

static void packet_bytes(const packet_stream_t *stream, uint32_t *value, size_t count)
{
    assert(stream != NULL && value != NULL && count <= sizeof(*value));
    size_t index = stream->position / PACKET_BYTE_BITS;
    if (stream->mode == PACKET_READ) {
        uint32_t result = 0;
        for (size_t i = 0; i < count; ++i)
            result |= (uint32_t)stream->input[index + i] << (i * PACKET_BYTE_BITS);
        *value = result;
        return;
    }
    for (size_t i = 0; i < count; ++i)
        stream->output[index + i] = (uint8_t)(*value >> (i * PACKET_BYTE_BITS));
}

static void packet_part(uint8_t *byte, size_t offset, uint32_t value)
{
    assert(byte != NULL && offset < PACKET_BYTE_BITS);
    if (offset == 0)
        *byte = (uint8_t)value;
    else
        *byte |= (uint8_t)(value << offset);
}

static void packet_unaligned(const packet_stream_t *stream, uint32_t *value, size_t width)
{
    assert(stream != NULL && value != NULL && width <= PACKET_WORD_BITS);
    bool reading = stream->mode == PACKET_READ;
    uint32_t result = 0;
    size_t done = 0;
    size_t offset = stream->position % PACKET_BYTE_BITS;
    size_t index = stream->position / PACKET_BYTE_BITS;
    while (done < width) {
        size_t left = PACKET_BYTE_BITS - offset;
        size_t take = width - done < left ? width - done : left;
        uint32_t mask = (UINT32_C(1) << take) - 1;
        if (reading)
            result |= (((uint32_t)stream->input[index] >> offset) & mask) << done;
        else
            packet_part(&stream->output[index], offset, (*value >> done) & mask);
        done += take;
        index++;
        offset = 0;
    }
    if (reading)
        *value = result;
}

static uint32_t packet_group(uint32_t remaining)
{
    uint32_t bits = remaining & (VAR_MORE - 1);
    return remaining >= VAR_MORE ? bits | VAR_MORE : bits;
}

static packet_status_t packet_constant(packet_stream_t *stream, uint32_t expected, size_t width)
{
    assert(stream != NULL);
    uint32_t value = expected;
    PACKET_TRY(packet_bits(stream, &value, width));
    return value == expected ? PACKET_OK : PACKET_ERR_IDENTITY;
}

static packet_status_t packet_receipts(packet_stream_t *stream, packet_ack_t *ack)
{
    assert(stream != NULL && ack != NULL);
    uint32_t valid = ack->valid ? 1u : 0u;
    uint32_t latest = valid ? ack->latest : 0;
    uint32_t bits = valid ? ack->bits : 0;
    PACKET_TRY(packet_bits(stream, &valid, PACKET_BYTE_BITS));
    if (valid > 1)
        return PACKET_ERR_FORMAT;
    PACKET_TRY(packet_bits(stream, &latest, PACKET_SHORT_BITS));
    PACKET_TRY(packet_bits(stream, &bits, PACKET_WORD_BITS));
    if (!valid && (latest || bits))
        return PACKET_ERR_FORMAT;
    *ack = (packet_ack_t){.valid = valid != 0, .latest = (uint16_t)latest, .bits = bits};
    return PACKET_OK;
}

static bool packet_is_due(const packet_slot_t *slot, uint64_t now_ms, uint32_t retry_ms)
{
    assert(slot != NULL && retry_ms > 0);
    if (!slot->pending)
        return false;
    return !slot->sent || (now_ms >= slot->sent_ms && now_ms - slot->sent_ms >= retry_ms);
}

static void packet_sent(packet_slot_t *slot, packet_message_t *out, uint64_t now_ms)
{
    assert(slot != NULL && slot->pending && out != NULL);
    slot->retried = slot->sent;
    slot->sent = true;
    slot->sent_ms = now_ms;
    *out = slot->message;
}

static void packet_sample(packet_tx_t *tx, const packet_slot_t *slot, uint64_t now_ms)
{
    assert(tx != NULL && slot != NULL && slot->sent && now_ms >= slot->sent_ms);
    double retry = slot->retried ? 1 : 0;
    if (!tx->has_sample)
        tx->retry_fraction = retry;
    tx->retry_fraction += SAMPLE_WEIGHT * (retry - tx->retry_fraction);
    tx->has_sample = true;
    if (!slot->retried) {
        double sample = (double)(now_ms - slot->sent_ms);
        if (!tx->has_rtt)
            tx->rtt_ms = sample;
        tx->rtt_ms += SAMPLE_WEIGHT * (sample - tx->rtt_ms);
        tx->has_rtt = true;
    }
}
