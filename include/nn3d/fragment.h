#ifndef NN_FRAGMENT_H
#define NN_FRAGMENT_H

#include "nn3d/packet.h"

/* A fragment occupies one reliable packet payload. Three little-endian 16-bit
 * fields carry message id, total byte count minus one and zero-based index.
 * Every piece except the last has exactly FRAGMENT_PAYLOAD bytes. */
enum {
    FRAGMENT_MAX_BYTES = 65536,
    FRAGMENT_HEADER_BYTES = 6,
    FRAGMENT_PAYLOAD = PACKET_PAYLOAD - FRAGMENT_HEADER_BYTES,
    FRAGMENT_MAX_COUNT = 1 + (FRAGMENT_MAX_BYTES - 1) / FRAGMENT_PAYLOAD,
    FRAGMENT_WORD_BITS = 32,
    FRAGMENT_WORDS = 1 + (FRAGMENT_MAX_COUNT - 1) / FRAGMENT_WORD_BITS
};

typedef enum {
    FRAGMENT_OK = 0,
    FRAGMENT_COMPLETE,
    FRAGMENT_IGNORED,
    FRAGMENT_FULL,
    FRAGMENT_ERR_ARG = -1,
    FRAGMENT_ERR_FORMAT = -2,
    FRAGMENT_ERR_CONFLICT = -3,
    FRAGMENT_ERR_TIME = -4
} fragment_status_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t offset;
    uint16_t id;
} fragment_tx_t;

typedef struct {
    uint8_t *data;
    size_t capacity;
    size_t size;
    size_t received;
    uint64_t started_ms;
    uint32_t timeout_ms;
    uint32_t present[FRAGMENT_WORDS];
    uint16_t id;
    bool active;
    bool seen;
} fragment_rx_t;

/* Start one nonempty message of at most FRAGMENT_MAX_BYTES. Keep the borrowed
 * input unchanged until all its pieces are queued. Use a dedicated reliable
 * channel, finish queueing each message before the next and increment id modulo
 * 65536. Treat the cursor as read-only between calls. */
fragment_status_t fragment_tx_init(fragment_tx_t *tx, uint16_t id, const uint8_t *data,
                                   size_t size);

/* Queue one piece. FRAGMENT_OK means more remain, FRAGMENT_COMPLETE means all
 * bytes have been copied into the reliable window. Keep driving packet_due and
 * packet_confirm until acknowledged. On FRAGMENT_FULL retry the same cursor
 * after space opens. Queueing does not require a 64 KiB staging buffer. */
fragment_status_t fragment_enqueue(fragment_tx_t *tx, packet_tx_t *channel);

/* Initialize once per peer and reliable channel. Borrows 1..FRAGMENT_MAX_BYTES
 * of caller storage, disjoint from incoming packet payloads. timeout_ms is
 * positive and covers the whole transfer from the first accepted fragment.
 * Use a fresh receiver for a new session. Treat fields as read-only. */
fragment_status_t fragment_init(fragment_rx_t *rx, uint8_t *storage, size_t capacity,
                                uint32_t timeout_ms);

/* Call once per tick, before polling, to observe timeouts even on an idle link.
 * True releases an incomplete set for reuse. The expired id cannot restart the
 * timer. Retry an abandoned transfer with a fresh id. Each fragment_receive also
 * checks expiry before parsing, even if its payload turns out to be malformed. */
bool fragment_expire(fragment_rx_t *rx, uint64_t now_ms);

/* Feed the exact payload and size from packet_pop. Valid fragments of the same
 * message may arrive in any order. FRAGMENT_COMPLETE publishes rx->data[0..size)
 * once, valid until the next message starts. FRAGMENT_OK means still assembling.
 * FRAGMENT_IGNORED covers duplicates and stale ids under packet_is_newer's half-range
 * rule. FRAGMENT_FULL means a newer message must wait or storage is too small.
 * FRAGMENT_ERR_FORMAT rejects malformed input. FRAGMENT_ERR_CONFLICT rejects
 * conflicting pieces of an active message. FRAGMENT_ERR_TIME flags a clock reversal.
 * Use monotonic time. The caller decides whether to abort or retry
 * after an expired transfer. Packet acknowledgements cover individual pieces. */
fragment_status_t fragment_receive(fragment_rx_t *rx, const uint8_t *payload, size_t size,
                                   uint64_t now_ms);

#endif /* NN_FRAGMENT_H */
