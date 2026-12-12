/* fragment.c: a bounded message cursor and one reassembly slot per reliable channel. */

#include <assert.h>
#include <string.h>

#include "nn3d/fragment.h"

_Static_assert(FRAGMENT_MAX_BYTES - 1 == UINT16_MAX, "Length code covers every message");
_Static_assert(FRAGMENT_PAYLOAD > 0, "A packet must hold fragment data");
_Static_assert(FRAGMENT_MAX_COUNT - 1 <= UINT16_MAX, "Fragment index fits on the wire");

typedef struct {
    uint32_t id;
    uint32_t last_byte;
    uint32_t index;
} fragment_header_t;

/* A validated interval of one message. Offset and length are byte counts. */
typedef struct {
    uint16_t id;
    size_t total;
    size_t index;
    size_t offset;
    size_t length;
} fragment_piece_t;

/* Transfer the three little-endian header fields in wire order. */
static bool fragment_header(packet_stream_t *stream, fragment_header_t *header);

/* Compute the canonical length once the offset is known to be valid. */
static size_t fragment_length(size_t total, size_t offset);

/* Reject out-of-bounds offsets before multiplication or receiver mutation. */
static bool fragment_parse(fragment_piece_t *piece, const uint8_t *payload, size_t size);

/* Admit a current or fresh message without restarting an active transfer. */
static fragment_status_t fragment_begin(fragment_rx_t *rx, const fragment_piece_t *piece,
                                        uint64_t now_ms);

/* Store a first arrival or compare a repeated piece with the accepted bytes. */
static fragment_status_t fragment_store(fragment_rx_t *rx, const fragment_piece_t *piece,
                                        const uint8_t *source);

fragment_status_t fragment_tx_init(fragment_tx_t *tx, uint16_t id, const uint8_t *data,
                                   size_t size)
{
    if (tx == NULL || data == NULL || size == 0 || size > FRAGMENT_MAX_BYTES)
        return FRAGMENT_ERR_ARG;
    *tx = (fragment_tx_t){.data = data, .size = size, .id = id};
    return FRAGMENT_OK;
}

fragment_status_t fragment_enqueue(fragment_tx_t *tx, packet_tx_t *channel)
{
    if (tx == NULL || channel == NULL || tx->size > FRAGMENT_MAX_BYTES ||
        tx->offset >= tx->size || tx->offset % FRAGMENT_PAYLOAD != 0 || tx->data == NULL)
        return FRAGMENT_ERR_ARG;
    fragment_header_t header = {
        .id = tx->id,
        .last_byte = (uint32_t)(tx->size - 1),
        .index = (uint32_t)(tx->offset / FRAGMENT_PAYLOAD)
    };
    uint8_t payload[PACKET_PAYLOAD] = {0};
    packet_stream_t stream = packet_writer(payload, FRAGMENT_HEADER_BYTES);
    if (!fragment_header(&stream, &header))
        return FRAGMENT_ERR_FORMAT;
    size_t length = fragment_length(tx->size, tx->offset);
    memcpy(payload + FRAGMENT_HEADER_BYTES, tx->data + tx->offset, length);
    packet_status_t status = packet_enqueue(channel, payload, FRAGMENT_HEADER_BYTES + length);
    if (status != PACKET_OK)
        return status == PACKET_FULL ? FRAGMENT_FULL : FRAGMENT_ERR_ARG;
    tx->offset += length;
    return tx->offset == tx->size ? FRAGMENT_COMPLETE : FRAGMENT_OK;
}

fragment_status_t fragment_init(fragment_rx_t *rx, uint8_t *storage, size_t capacity,
                                uint32_t timeout_ms)
{
    if (rx == NULL || storage == NULL || capacity == 0 || capacity > FRAGMENT_MAX_BYTES ||
        timeout_ms == 0)
        return FRAGMENT_ERR_ARG;
    *rx = (fragment_rx_t){.data = storage, .capacity = capacity, .timeout_ms = timeout_ms};
    return FRAGMENT_OK;
}

bool fragment_expire(fragment_rx_t *rx, uint64_t now_ms)
{
    if (rx == NULL || !rx->active || now_ms < rx->started_ms ||
        now_ms - rx->started_ms < rx->timeout_ms)
        return false;
    rx->active = false;
    rx->size = 0;
    rx->received = 0;
    return true;
}

fragment_status_t fragment_receive(fragment_rx_t *rx, const uint8_t *payload, size_t size,
                                   uint64_t now_ms)
{
    if (rx == NULL || rx->data == NULL || rx->timeout_ms == 0)
        return FRAGMENT_ERR_ARG;
    /* Expiry precedes parsing, even for a malformed datagram. */
    (void)fragment_expire(rx, now_ms);
    if (payload == NULL)
        return FRAGMENT_ERR_ARG;
    fragment_piece_t piece = {0};
    if (!fragment_parse(&piece, payload, size))
        return FRAGMENT_ERR_FORMAT;
    fragment_status_t status = fragment_begin(rx, &piece, now_ms);
    if (status != FRAGMENT_OK)
        return status;
    return fragment_store(rx, &piece, payload + FRAGMENT_HEADER_BYTES);
}

static bool fragment_header(packet_stream_t *stream, fragment_header_t *header)
{
    assert(stream != NULL && header != NULL);
    return packet_bits(stream, &header->id, PACKET_SHORT_BITS) == PACKET_OK &&
           packet_bits(stream, &header->last_byte, PACKET_SHORT_BITS) == PACKET_OK &&
           packet_bits(stream, &header->index, PACKET_SHORT_BITS) == PACKET_OK;
}

static size_t fragment_length(size_t total, size_t offset)
{
    assert(offset < total && total <= FRAGMENT_MAX_BYTES);
    size_t remaining = total - offset;
    return remaining < FRAGMENT_PAYLOAD ? remaining : FRAGMENT_PAYLOAD;
}

static bool fragment_parse(fragment_piece_t *piece, const uint8_t *payload, size_t size)
{
    assert(piece != NULL && payload != NULL);
    if (size <= FRAGMENT_HEADER_BYTES || size > PACKET_PAYLOAD)
        return false;
    packet_stream_t stream = packet_reader(payload, FRAGMENT_HEADER_BYTES);
    fragment_header_t header = {0};
    if (!fragment_header(&stream, &header))
        return false;
    size_t total = (size_t)header.last_byte + 1;
    if (total > FRAGMENT_MAX_BYTES || header.index > (total - 1) / FRAGMENT_PAYLOAD)
        return false;
    size_t offset = (size_t)header.index * FRAGMENT_PAYLOAD;
    size_t length = fragment_length(total, offset);
    if (size - FRAGMENT_HEADER_BYTES != length)
        return false;
    *piece = (fragment_piece_t){
        .id = (uint16_t)header.id, .total = total, .index = header.index,
        .offset = offset, .length = length
    };
    return true;
}

static fragment_status_t fragment_begin(fragment_rx_t *rx, const fragment_piece_t *piece,
                                        uint64_t now_ms)
{
    assert(rx != NULL && piece != NULL);
    if (rx->active && piece->id == rx->id) {
        if (piece->total != rx->size)
            return FRAGMENT_ERR_CONFLICT;
        return now_ms < rx->started_ms ? FRAGMENT_ERR_TIME : FRAGMENT_OK;
    }
    if (rx->seen && !packet_is_newer(piece->id, rx->id))
        return FRAGMENT_IGNORED;
    if (rx->active || piece->total > rx->capacity)
        return FRAGMENT_FULL;
    rx->seen = true;
    rx->active = true;
    rx->id = piece->id;
    rx->size = piece->total;
    rx->received = 0;
    rx->started_ms = now_ms;
    memset(rx->present, 0, sizeof(rx->present));
    return FRAGMENT_OK;
}

static fragment_status_t fragment_store(fragment_rx_t *rx, const fragment_piece_t *piece,
                                        const uint8_t *source)
{
    assert(rx != NULL && rx->active && piece->index < FRAGMENT_MAX_COUNT);
    assert(piece->offset + piece->length <= rx->capacity && source != NULL);
    uint32_t *word = &rx->present[piece->index / FRAGMENT_WORD_BITS];
    uint32_t bit = UINT32_C(1) << (piece->index % FRAGMENT_WORD_BITS);
    uint8_t *destination = rx->data + piece->offset;
    if ((*word & bit) != 0) {
        bool same = memcmp(destination, source, piece->length) == 0;
        return same ? FRAGMENT_IGNORED : FRAGMENT_ERR_CONFLICT;
    }
    memcpy(destination, source, piece->length);
    *word |= bit;
    rx->received += piece->length;
    if (rx->received < rx->size)
        return FRAGMENT_OK;
    rx->active = false;
    return FRAGMENT_COMPLETE;
}
