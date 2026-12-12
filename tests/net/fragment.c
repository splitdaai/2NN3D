/* Tests fragment boundaries and reliable delivery over a lossy virtual link. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/fragment.h"
#include "nn3d/net.h"
#include "packet_test.h"

enum {
    TIMEOUT_MS = 30000,
    DRAIN_MS = 50,
    START_SEQUENCE = 65520,
    CANARY = 0xa5,
    LENGTH_LO = 2,
    LENGTH_HI = 3,
    INDEX_LO = 4,
    INDEX_HI = 5,
    BOUNDARY_PARTS = 2,
    SEED_SECOND = 275,
    SEED_THIRD = 939,
    SEED_HEAVY_LOSS = 911,
    TRANSFER_ID = 42
};

typedef struct {
    fragment_rx_t ordered;
    fragment_rx_t raw;
    size_t attempts;
    size_t pieces;
    size_t full;
    size_t delivered;
    size_t direct;
    size_t duplicates;
    size_t reordered;
} fragment_progress_t;

static const packet_identity_t ID = {.protocol = 0x34121234, .version = 1, .salt = 0x45322354};
/* Keep the message and packet windows off the small WebAssembly stack. */
static uint8_t source[FRAGMENT_MAX_BYTES];
static uint8_t storage[FRAGMENT_MAX_BYTES + 2];
static uint8_t unordered[FRAGMENT_MAX_BYTES];
static packet_message_t parts[FRAGMENT_MAX_COUNT];
static packet_tx_t tx;
static packet_rx_t rx;

/* Splits source using the public cursor and saves complete payloads for direct tests. */
static size_t fragment_test_split(size_t size, uint16_t id);
/* Check an independent example, all truncations and malformed lengths and indices. */
static void fragment_test_wire(void);
/* Reassemble every boundary case in reverse order, including repeated fragments. */
static void fragment_test_boundaries(void);
/* Cover every possible wire index for the largest legal message. */
static void fragment_test_indices(void);
/* Exercise the final fragment at every declared size, with exact and short buffers. */
static void fragment_test_lengths(void);
/* Check absolute deadlines, conflicting messages, retired ids and wraparound. */
static void fragment_test_expiry(void);
/* Exercise format and conflict failures with a two-part transfer. */
static void fragment_test_malformed(void);
/* Fill the send window until the caller must retry and send all currently due messages. */
static void fragment_test_transmit(fragment_progress_t *progress, fragment_tx_t *cursor,
                                   packet_test_endpoint_t sender, uint32_t now);
/* Drain the ordered stream and require exactly one reassembly. */
static void fragment_test_ordered(fragment_progress_t *progress, uint32_t now);
/* Check the raw and ordered paths on the same incoming fragments. */
static void fragment_test_receive(fragment_progress_t *progress,
                                  packet_test_endpoint_t receiver, uint32_t now);
/* Check that an abandoned transfer releases its slot without receiving any more bytes. */
static void fragment_test_abandoned(void);
/* Prepare independent reassembly slots and a fresh reliable pair. */
static void fragment_test_reset(fragment_progress_t *progress, fragment_tx_t *cursor);
/* Check the complete reliable path and independently feed raw reordered fragments. */
static void fragment_test_delivery(uint32_t seed, uint32_t loss);

/* Reassemble one boundary case in reverse order with two guard bytes. */
static void fragment_test_boundary(size_t length, uint16_t id);

/* Match the last piece of a declared message against exact and short capacities. */
static void fragment_test_length(uint8_t *bytes, uint32_t code);

/* Compare direct and ordered reassembly for one arrival. */
static void fragment_test_piece(fragment_progress_t *progress, packet_test_endpoint_t receiver,
                                const net_event_t *event, uint32_t now);

int main(void)
{
    uint32_t random = UINT32_C(0x15392ab1);
    for (size_t i = 0; i < sizeof(source); i++)
        source[i] = (uint8_t)(packet_test_draw(&random) >> TEST_HIGH_SHIFT);
    fragment_test_wire();
    fragment_test_boundaries();
    fragment_test_indices();
    fragment_test_lengths();
    fragment_test_expiry();
    fragment_test_abandoned();
    puts("PASS all wire lengths and indices, duplicates, deadlines and slot reuse");
    fragment_test_delivery(1, 0);
    fragment_test_delivery(TEST_SEED, TEST_LOSS_20);
    fragment_test_delivery(SEED_SECOND, TEST_LOSS_20);
    fragment_test_delivery(SEED_THIRD, TEST_LOSS_20);
    fragment_test_delivery(SEED_HEAVY_LOSS, TEST_LOSS_50);
    return EXIT_SUCCESS;
}

static size_t fragment_test_split(size_t size, uint16_t id)
{
    fragment_tx_t cursor = {0};
    memset(&tx, 0, sizeof(tx));
    CHECK(fragment_tx_init(&cursor, id, source, size) == FRAGMENT_OK);
    size_t count = 1 + (size - 1) / FRAGMENT_PAYLOAD;
    CHECK(count <= FRAGMENT_MAX_COUNT);
    for (size_t i = 0; i < count; i++) {
        fragment_status_t status = fragment_enqueue(&cursor, &tx);
        CHECK(status == (i + 1 == count ? FRAGMENT_COMPLETE : FRAGMENT_OK));
        CHECK(packet_due(&tx, &parts[i], 0, TEST_RETRY_MS));
        packet_ack_t ack = {.valid = true, .latest = parts[i].sequence};
        CHECK(packet_confirm(&tx, &ack, 1) == 1);
    }
    CHECK(cursor.offset == size && fragment_enqueue(&cursor, &tx) == FRAGMENT_ERR_ARG);
    return count;
}

static void fragment_test_wire(void)
{
    fragment_tx_t cursor = {0};
    fragment_rx_t receiver = {0};
    CHECK(fragment_receive(&receiver, source, 1, 0) == FRAGMENT_ERR_ARG);
    CHECK(fragment_tx_init(&cursor, 0, source, 0) == FRAGMENT_ERR_ARG);
    CHECK(fragment_tx_init(&cursor, 0, source, SIZE_MAX) == FRAGMENT_ERR_ARG);
    CHECK(fragment_tx_init(&cursor, 0, NULL, 1) == FRAGMENT_ERR_ARG);
    CHECK(fragment_init(&receiver, storage, 1, 0) == FRAGMENT_ERR_ARG);
    CHECK(fragment_init(&receiver, storage, 0, 1) == FRAGMENT_ERR_ARG);
    CHECK(fragment_init(&receiver, NULL, 1, 1) == FRAGMENT_ERR_ARG);
    CHECK(fragment_init(&receiver, storage, sizeof(storage), 1) == FRAGMENT_ERR_ARG);
    CHECK(fragment_test_split(251, 0x3412) == 2);
    const uint8_t first[] = {0x12, 0x34, 0xfa, 0, 0, 0};
    const uint8_t last[] = {0x12, 0x34, 0xfa, 0, 1, 0};
    CHECK(parts[0].size == PACKET_PAYLOAD && !memcmp(parts[0].data, first, sizeof(first)));
    CHECK(parts[1].size == sizeof(last) + 1 && !memcmp(parts[1].data, last, sizeof(last)));
    CHECK(parts[1].data[sizeof(last)] == source[250]);
    CHECK(fragment_init(&receiver, storage, 250, TIMEOUT_MS) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 0) == FRAGMENT_FULL);
    CHECK(!receiver.active && !receiver.seen);
    fragment_test_malformed();
}

static void fragment_test_malformed(void)
{
    fragment_rx_t receiver = {0};
    CHECK(fragment_init(&receiver, storage, 251, TIMEOUT_MS) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, NULL, 1, 0) == FRAGMENT_ERR_ARG);
    CHECK(fragment_receive(&receiver, parts[0].data, SIZE_MAX, 0) == FRAGMENT_ERR_FORMAT);
    for (size_t i = 0; i < BOUNDARY_PARTS; i++) {
        for (size_t size = 0; size < parts[i].size; size++)
            CHECK(fragment_receive(&receiver, parts[i].data, size, 0) == FRAGMENT_ERR_FORMAT);
        size_t longer = (size_t)parts[i].size + 1;
        CHECK(fragment_receive(&receiver, parts[i].data, longer, 0) == FRAGMENT_ERR_FORMAT);
    }
    CHECK(!receiver.active && !receiver.seen);
    packet_message_t copy = parts[0];
    CHECK(fragment_receive(&receiver, copy.data, copy.size, 10) == FRAGMENT_OK);
    copy.data[LENGTH_LO]++;
    CHECK(fragment_receive(&receiver, copy.data, copy.size, 11) == FRAGMENT_ERR_CONFLICT);
    copy = parts[0];
    copy.data[FRAGMENT_HEADER_BYTES] ^= 1;
    CHECK(fragment_receive(&receiver, copy.data, copy.size, 12) == FRAGMENT_ERR_CONFLICT);
    CHECK(receiver.received == 250 && receiver.started_ms == 10);
    CHECK(fragment_receive(&receiver, parts[1].data, parts[1].size, 13) == FRAGMENT_COMPLETE);
    CHECK(!memcmp(receiver.data, source, receiver.size));
}

static void fragment_test_boundary(size_t length, uint16_t id)
{
    size_t count = fragment_test_split(length, id);
    memset(storage, CANARY, sizeof(storage));
    fragment_rx_t receiver = {0};
    CHECK(fragment_init(&receiver, storage + 1, length, TIMEOUT_MS) == FRAGMENT_OK);
    for (size_t remaining = count; remaining > 0; remaining--) {
        const packet_message_t *part = &parts[remaining - 1];
        uint64_t now = count - remaining;
        fragment_status_t status = fragment_receive(&receiver, part->data, part->size, now);
        CHECK(status == (remaining == 1 ? FRAGMENT_COMPLETE : FRAGMENT_OK));
        CHECK(fragment_receive(&receiver, part->data, part->size, now) == FRAGMENT_IGNORED);
    }
    CHECK(receiver.size == length && !receiver.active && receiver.received == length);
    CHECK(storage[0] == CANARY && storage[length + 1] == CANARY);
    CHECK(!memcmp(source, receiver.data, length));
    CHECK(!fragment_expire(&receiver, UINT64_MAX));
}

static void fragment_test_boundaries(void)
{
    const size_t lengths[] = {1, 249, 250, 251, 499, 500, 501, 8000, 8001, 65535, 65536};
    for (size_t n = 0; n < sizeof(lengths) / sizeof(lengths[0]); n++) {
        fragment_test_boundary(lengths[n], (uint16_t)n);
    }
}

static void fragment_test_indices(void)
{
    CHECK(fragment_test_split(FRAGMENT_MAX_BYTES, 1) == FRAGMENT_MAX_COUNT);
    fragment_rx_t receiver = {0};
    memset(storage, CANARY, sizeof(storage));
    CHECK(fragment_init(&receiver, storage + 1, FRAGMENT_MAX_BYTES, TIMEOUT_MS) == FRAGMENT_OK);
    packet_message_t full = parts[0];
    CHECK(full.data[LENGTH_LO] == UINT8_MAX && full.data[LENGTH_HI] == UINT8_MAX);
    for (uint32_t i = 0; i <= UINT16_MAX; i++) {
        full.data[INDEX_LO] = (uint8_t)i;
        full.data[INDEX_HI] = (uint8_t)(i >> PACKET_BYTE_BITS);
        fragment_status_t status = fragment_receive(&receiver, full.data, full.size, 0);
        CHECK(status == (i < FRAGMENT_MAX_COUNT - 1 ? FRAGMENT_OK : FRAGMENT_ERR_FORMAT));
    }
    const packet_message_t *tail = &parts[FRAGMENT_MAX_COUNT - 1];
    CHECK(fragment_receive(&receiver, tail->data, tail->size, 1) == FRAGMENT_COMPLETE);
    CHECK(receiver.received == FRAGMENT_MAX_BYTES && storage[0] == CANARY);
    CHECK(storage[FRAGMENT_MAX_BYTES + 1] == CANARY);
}

static void fragment_test_length(uint8_t *bytes, uint32_t code)
{
    fragment_rx_t receiver = {0};
    size_t total = (size_t)code + 1;
    uint32_t index = code / FRAGMENT_PAYLOAD;
    size_t tail = 1 + code % FRAGMENT_PAYLOAD;
    size_t size = FRAGMENT_HEADER_BYTES + tail;
    bytes[LENGTH_LO] = (uint8_t)code;
    bytes[LENGTH_HI] = (uint8_t)(code >> PACKET_BYTE_BITS);
    bytes[INDEX_LO] = (uint8_t)index;
    bytes[INDEX_HI] = (uint8_t)(index >> PACKET_BYTE_BITS);
    storage[0] = CANARY;
    storage[total] = CANARY;
    storage[total + 1] = CANARY;
    if (total > 1) {
        CHECK(fragment_init(&receiver, storage + 1, total - 1, TIMEOUT_MS) == FRAGMENT_OK);
        CHECK(fragment_receive(&receiver, bytes, size, 0) == FRAGMENT_FULL);
        CHECK(storage[total] == CANARY && !receiver.seen);
    }
    CHECK(fragment_init(&receiver, storage + 1, total, TIMEOUT_MS) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, bytes, size - 1, 0) == FRAGMENT_ERR_FORMAT);
    CHECK(fragment_receive(&receiver, bytes, size + 1, 0) == FRAGMENT_ERR_FORMAT);
    fragment_status_t status = fragment_receive(&receiver, bytes, size, 0);
    CHECK(status == (index == 0 ? FRAGMENT_COMPLETE : FRAGMENT_OK));
    CHECK(receiver.size == total && receiver.received == tail);
    CHECK(storage[0] == CANARY && storage[total] == 0 && storage[total + 1] == CANARY);
}

static void fragment_test_lengths(void)
{
    uint8_t bytes[PACKET_PAYLOAD] = {0};
    for (uint32_t code = 0; code <= UINT16_MAX; code++) {
        fragment_test_length(bytes, code);
    }
}

static void fragment_test_expiry(void)
{
    fragment_rx_t receiver = {0};
    CHECK(fragment_init(&receiver, storage, FRAGMENT_MAX_BYTES, 10) == FRAGMENT_OK);
    CHECK(fragment_test_split(501, UINT16_MAX) == 3);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 20) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, parts[1].data, parts[1].size, 19) == FRAGMENT_ERR_TIME);
    CHECK(!fragment_expire(&receiver, 19));
    CHECK(fragment_receive(&receiver, parts[1].data, parts[1].size, 28) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 29) == FRAGMENT_IGNORED);
    packet_message_t late = parts[2];
    CHECK(fragment_test_split(1, 0) == 1);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 29) == FRAGMENT_FULL);
    CHECK(!fragment_expire(&receiver, 29) && fragment_expire(&receiver, 30));
    CHECK(!receiver.active && receiver.size == 0 && receiver.received == 0);
    CHECK(fragment_receive(&receiver, late.data, late.size, 31) == FRAGMENT_IGNORED);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 32) == FRAGMENT_COMPLETE);
    CHECK(receiver.id == 0 && receiver.size == 1 && receiver.data[0] == source[0]);
    CHECK(fragment_receive(&receiver, late.data, late.size, 33) == FRAGMENT_IGNORED);
    CHECK(fragment_test_split(1, 32768) == 1);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 34) == FRAGMENT_IGNORED);
    CHECK(fragment_test_split(251, 1) == 2);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, 35) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, parts[0].data, 1, 45) == FRAGMENT_ERR_FORMAT);
    CHECK(!receiver.active && !receiver.size);
    CHECK(fragment_test_split(251, 2) == 2);
    uint64_t start = UINT64_MAX - 10;
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, start) == FRAGMENT_OK);
    CHECK(!fragment_expire(&receiver, UINT64_MAX - 1));
    CHECK(fragment_receive(&receiver, parts[1].data, parts[1].size, UINT64_MAX) ==
          FRAGMENT_IGNORED);
    CHECK(!receiver.active && !fragment_expire(&receiver, UINT64_MAX));
}

static void fragment_test_abandoned(void)
{
    net_t *pair[TEST_SIDES] = {0};
    net_loop_config_t config = {.seed = 1};
    net_event_t event = {0};
    CHECK(net_loop_create(pair, &config) == NET_OK);
    CHECK(net_poll(pair[0], &event) == NET_OK && event.kind == NET_CONNECTED);
    CHECK(fragment_test_split(FRAGMENT_MAX_BYTES, 8) == FRAGMENT_MAX_COUNT);
    packet_test_endpoint_t sender = {.net = pair[0], .peer = event.peer};
    packet_test_send(sender, ID, parts[0], (packet_ack_t){0});
    CHECK(net_poll(pair[1], &event) == NET_OK && event.kind == NET_CONNECTED);
    CHECK(net_poll(pair[1], &event) == NET_OK && event.kind == NET_DATAGRAM);
    packet_stream_t stream = packet_reader(event.bytes, event.size);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    CHECK(packet_frame(&stream, &message, &ack, ID) == PACKET_OK);
    fragment_rx_t receiver = {0};
    CHECK(fragment_init(&receiver, storage, FRAGMENT_MAX_BYTES, TIMEOUT_MS) == FRAGMENT_OK);
    CHECK(fragment_receive(&receiver, message.data, message.size, 0) == FRAGMENT_OK);
    CHECK(net_loop_advance(pair[0], TIMEOUT_MS) == NET_OK);
    CHECK(net_poll(pair[1], &event) == NET_EMPTY && fragment_expire(&receiver, TIMEOUT_MS));
    CHECK(fragment_test_split(1, 9) == 1);
    CHECK(fragment_receive(&receiver, parts[0].data, parts[0].size, TIMEOUT_MS) ==
          FRAGMENT_COMPLETE);
    net_destroy(pair[0]);
    net_destroy(pair[1]);
}

static void fragment_test_transmit(fragment_progress_t *progress, fragment_tx_t *cursor,
                                   packet_test_endpoint_t sender, uint32_t now)
{
    while (cursor->offset < cursor->size) {
        size_t before = cursor->offset;
        fragment_status_t status = fragment_enqueue(cursor, &tx);
        if (status == FRAGMENT_FULL) {
            CHECK(cursor->offset == before);
            progress->full++;
            break;
        }
        CHECK(status == FRAGMENT_OK || status == FRAGMENT_COMPLETE);
    }
    packet_message_t message = {0};
    while (packet_due(&tx, &message, now, TEST_RETRY_MS)) {
        packet_test_send(sender, ID, message, (packet_ack_t){0});
        progress->attempts++;
    }
}

static void fragment_test_ordered(fragment_progress_t *progress, uint32_t now)
{
    packet_message_t message = {0};
    while (packet_pop(&rx, &message)) {
        CHECK(message.sequence == (uint16_t)(START_SEQUENCE + progress->pieces));
        progress->pieces++;
        fragment_status_t status = fragment_receive(&progress->ordered, message.data,
                                                    message.size, now);
        if (status == FRAGMENT_COMPLETE)
            progress->delivered++;
        else
            CHECK(status == FRAGMENT_OK);
    }
}

static void fragment_test_piece(fragment_progress_t *progress, packet_test_endpoint_t receiver,
                                const net_event_t *event, uint32_t now)
{
    packet_stream_t stream = packet_reader(event->bytes, event->size);
    packet_ack_t ack = {0};
    packet_message_t message = {0};
    CHECK(packet_frame(&stream, &message, &ack, ID) == PACKET_OK && message.size > 0);

    /* Also exercise the fragment bitmap before the channel strips duplicates. */
    fragment_status_t status = fragment_receive(&progress->raw, message.data,
                                                message.size, now);
    if (status == FRAGMENT_COMPLETE)
        progress->direct++;
    else if (status == FRAGMENT_IGNORED)
        progress->duplicates++;
    else
        CHECK(status == FRAGMENT_OK);
    if (packet_accept(&rx, &message) && message.sequence != rx.next)
        progress->reordered++;
    packet_test_send(receiver, ID, (packet_message_t){0}, rx.ack);
    fragment_test_ordered(progress, now);
}

static void fragment_test_receive(fragment_progress_t *progress,
                                  packet_test_endpoint_t receiver, uint32_t now)
{
    net_event_t event = {0};
    while (packet_test_poll(receiver.net, &event)) {
        fragment_test_piece(progress, receiver, &event, now);
    }
}

static void fragment_test_reset(fragment_progress_t *progress, fragment_tx_t *cursor)
{
    memset(&tx, 0, sizeof(tx));
    memset(&rx, 0, sizeof(rx));
    for (size_t i = 0; i < sizeof(source); i++) {
        storage[i] = (uint8_t)~source[i];
        unordered[i] = storage[i];
    }
    tx.first = START_SEQUENCE;
    tx.next = START_SEQUENCE;
    rx.next = START_SEQUENCE;
    CHECK(fragment_tx_init(cursor, TRANSFER_ID, source, sizeof(source)) == FRAGMENT_OK);
    CHECK(fragment_init(&progress->ordered, storage, sizeof(source), TIMEOUT_MS) == FRAGMENT_OK);
    CHECK(fragment_init(&progress->raw, unordered, sizeof(source), TIMEOUT_MS) == FRAGMENT_OK);
}

static void fragment_test_delivery(uint32_t seed, uint32_t loss)
{
    net_loop_config_t config = packet_test_config(seed, loss, true);
    packet_test_endpoint_t ends[TEST_SIDES] = {0};
    packet_test_open(ends, &config);
    fragment_progress_t progress = {0};
    fragment_tx_t cursor = {0};
    fragment_test_reset(&progress, &cursor);
    uint32_t end = 0;
    for (uint32_t now = 0; now < TIMEOUT_MS; now++) {
        fragment_test_transmit(&progress, &cursor, ends[TEST_CLIENT], now);
        fragment_test_receive(&progress, ends[TEST_SERVER], now);
        packet_test_confirm(&tx, ends[TEST_CLIENT].net, ID, now);
        CHECK(!fragment_expire(&progress.raw, now) && !fragment_expire(&progress.ordered, now));
        if (end == 0 && cursor.offset == cursor.size && tx.first == tx.next)
            end = now + DRAIN_MS;
        if (now == end && end != 0)
            break;
        CHECK(net_loop_advance(ends[TEST_CLIENT].net, 1) == NET_OK);
    }
    CHECK(end != 0 && end < TIMEOUT_MS && progress.full > 0);
    CHECK(progress.pieces == FRAGMENT_MAX_COUNT);
    CHECK(progress.delivered == 1 && progress.direct == 1);
    CHECK(progress.duplicates > 0 && progress.reordered > 0);
    CHECK(progress.ordered.size == sizeof(source) && progress.raw.size == sizeof(source));
    CHECK(!memcmp(progress.ordered.data, source, sizeof(source)));
    CHECK(!memcmp(progress.raw.data, source, sizeof(source)));
    CHECK(loss == 0 || progress.attempts > progress.pieces);
    printf("PASS seed %u loss %u%% bytes %zu pieces %zu attempts %zu duplicates %zu "
           "reordered %zu delivered %zu acked by %u ms\n",
           (unsigned)seed, (unsigned)(loss / TEST_PERCENT), progress.ordered.size,
           progress.pieces, progress.attempts, progress.duplicates, progress.reordered,
           progress.delivered, (unsigned)(end - DRAIN_MS));
    net_destroy(ends[TEST_CLIENT].net);
    net_destroy(ends[TEST_SERVER].net);
}
