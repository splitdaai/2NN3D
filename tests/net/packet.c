/* Packet bit fields, rolling loss and ordered delivery over a simulated link. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/net.h"
#include "nn3d/packet.h"
#include "packet_test.h"

enum {
    START = 65530,
    COUNT = 150000,
    PERIOD = 5,
    DELAY = 4,
    LOSS_STEP = 500,
    STEP_MS = 1,
    TIMEOUT_MS = 60000,
    START_SEQUENCE = 65436,
    MESSAGES = 500,
    HALF_RANGE = 32768,
    MAX_FIELD = 100,
    CODEC_RUNS = 10000,
    CODEC_BUFFER = 16,
    SMALL_MIN = 4,
    SMALL_MAX = 16,
    FIELD_BITS = 12,
    PASSES = 2,
    ACK_FLAG_OFFSET = 12,
    WINDOW_RETRY_MS = 50
};

/* Keep the reliable windows off the WebAssembly stack. Reset for every scenario. */
static packet_tx_t tx;
static packet_rx_t rx;

typedef struct {
    packet_ack_t latest;
    uint16_t previous;
    uint32_t queued;
    uint32_t delivered;
    uint32_t unreliable;
    uint32_t attempts;
} packet_progress_t;

static const packet_identity_t ID = {.protocol = 0x12345678, .salt = 0x76543210, .version = 7};

/* Check the serial number half-range, wrap and exact bitmap boundaries. */
static void packet_test_history(void);
/* Compare mature ack decisions against a separate loss schedule across wraps. */
static void packet_test_loss(void);
/* Check scalar codecs at non-byte offsets and several invalid encodings. */
static void packet_test_codec(void);
/* Check fixed wire bytes and output boundaries against an independent example. */
static void packet_test_wire(void);
/* Check every frame size, wrong identity and every byte truncation. */
static void packet_test_frames(void);
/* Lose the first message and a reply, holding the ordered window full over a wrap. */
static void packet_test_window(void);
/* One packet fits each retry interval. Let replies lag a full window across wrap. */
static void packet_test_paced(void);
/* Check a gap wider than the entire acknowledgement history. */
static void packet_test_gap(void);
/* Check malformed scalar encodings and the distinction between range and width. */
static void packet_test_errors(void);
/* Exercise the packed bit path across four byte boundaries. */
static void packet_test_unaligned(void);
/* Check selective acknowledgement scheduling within a partially filled batch. */
static void packet_test_burst(uint64_t now, uint32_t retry_ms);
/* Reset the ordered windows with the same initial sequence. */
static void packet_test_reset(uint16_t start);
/* Offer at most one new message, then drain eligible sends within the pacing limit. */
static void packet_test_offer(packet_progress_t *progress, packet_test_endpoint_t client,
                             uint32_t now, bool paced);
/* Check latest-only progress independently of the reliable ordered stream. */
static void packet_test_receive(packet_progress_t *progress, packet_test_endpoint_t server);
/* Exercise both directions with either a full drain or one send per retry interval. */
static void packet_test_loop(uint32_t loss, bool disorder, bool paced);

/* Merge the current receipt with any delayed report for this schedule entry. */
static void packet_test_report(packet_loss_t *loss, packet_ack_t *ack, uint32_t i);

/* Round-trip a scalar record with a varying first field width. */
static void packet_test_scalars(uint32_t draw, uint32_t n, packet_quantization_t field);

/* Check the exact frame and every shorter read, preserving the destination on failure. */
static void packet_test_frame(uint8_t *buf, packet_message_t message, packet_ack_t sent);

/* Compare newest-only and ordered delivery of one incoming message. */
static void packet_test_deliver(packet_progress_t *progress, packet_test_endpoint_t server,
                                const net_event_t *event);

int main(void)
{
    packet_test_history();
    packet_test_loss();
    packet_test_gap();
    packet_test_codec();
    packet_test_errors();
    packet_test_wire();
    packet_test_unaligned();
    packet_test_frames();
    packet_test_window();
    packet_test_paced();
    puts("PASS packet codec, truncation, sequence wrap, duplicate and retry checks");
    packet_test_loop(0, false, false);
    packet_test_loop(0, false, true);
    for (uint32_t loss = 0; loss <= TEST_LOSS_50; loss += LOSS_STEP) {
        packet_test_loop(loss, true, false);
        packet_test_loop(loss, true, true);
    }
    puts("PASS upstream loopback");
    return EXIT_SUCCESS;
}

static void packet_test_history(void)
{
    packet_ack_t ack = {0};
    CHECK(!packet_is_acked(&ack, 0));
    for (uint32_t i = 0; i <= UINT16_MAX; i++) {
        uint16_t sequence = (uint16_t)i;
        CHECK(packet_is_newer((uint16_t)(sequence + 1), sequence));
        CHECK(!packet_is_newer(sequence, (uint16_t)(sequence + 1)));
        CHECK(!packet_is_newer(sequence, (uint16_t)(sequence + HALF_RANGE)));
    }
    CHECK(packet_record(&ack, 65534));
    CHECK(packet_record(&ack, 1) && ack.bits == 4);
    CHECK(packet_record(&ack, 65535) && ack.bits == 6);
    CHECK(packet_record(&ack, 0) && ack.bits == 7 && ack.latest == 1);
    CHECK(!packet_record(&ack, 0) && !packet_record(&ack, 1));
    CHECK(packet_record(&ack, 33) && ack.bits == UINT32_C(0x80000000));
    CHECK(packet_is_acked(&ack, 1) && !packet_is_acked(&ack, 0));
    CHECK(!packet_record(&ack, 0));
    CHECK(packet_record(&ack, 66) && ack.bits == 0);
    CHECK(!packet_record(&ack, 32834) && ack.latest == 66);
}

static void packet_test_report(packet_loss_t *loss, packet_ack_t *ack, uint32_t i)
{
    uint16_t sequence = (uint16_t)(START + i);
    uint16_t next = (uint16_t)(sequence + 1);
    if (i % PERIOD == 0)
        return;
    /* Delay one receipt, then merge an older report with that bit set. */
    if (i % PERIOD != 1) {
        CHECK(packet_record(ack, sequence));
        CHECK(packet_loss_update(loss, ack, next));
    }
    if (i % PERIOD == DELAY) {
        packet_ack_t late = {.valid = true, .latest = (uint16_t)(sequence - DELAY + 1)};
        CHECK(packet_loss_update(loss, &late, next));
    }
    if (ack->valid)
        CHECK(packet_loss_update(loss, ack, next));
}

static void packet_test_loss(void)
{
    packet_loss_t loss = {.first = START};
    packet_ack_t ack = {0};
    CHECK(!packet_loss_update(&loss, &ack, START));
    CHECK(packet_loss_fraction(&loss) == 0);
    for (uint32_t i = 0; i < COUNT; i++) {
        packet_test_report(&loss, &ack, i);
    }
    CHECK(loss.evaluated == COUNT - PACKET_ACK_BITS - 1);
    CHECK(loss.missed == (loss.evaluated + PERIOD - 1) / PERIOD);
    CHECK(fabs(packet_loss_fraction(&loss) - 0.2) < 0.00001);
    uint16_t next = (uint16_t)((START + COUNT) & UINT16_MAX);
    packet_ack_t future = {.valid = true, .latest = next};
    CHECK(!packet_loss_update(&loss, &future, next));
    future.latest = (uint16_t)(loss.first - 1);
    CHECK(!packet_loss_update(&loss, &future, next));
    printf("PASS ack loss %llu/%llu, fraction %.6f\n",
           (unsigned long long)loss.missed, (unsigned long long)loss.evaluated,
           packet_loss_fraction(&loss));
}

static void packet_test_gap(void)
{
    enum { JUMP = 500 };
    packet_loss_t loss = {0};
    packet_ack_t ack = {.valid = true, .latest = JUMP, .bits = UINT32_MAX};
    CHECK(packet_loss_update(&loss, &ack, JUMP + 1));
    CHECK(loss.evaluated == JUMP - PACKET_ACK_BITS && loss.missed == loss.evaluated);
    ack.latest = JUMP + PACKET_ACK_BITS + 1;
    CHECK(packet_loss_update(&loss, &ack, (uint16_t)(ack.latest + 1)));
    CHECK(loss.evaluated == JUMP + 1 && loss.missed == JUMP - PACKET_ACK_BITS);
}

static void packet_test_scalars(uint32_t draw, uint32_t n, packet_quantization_t field)
{
    uint32_t number = n == 0 ? UINT32_MAX : draw;
    uint32_t small = n % (SMALL_MAX - SMALL_MIN + 1) + SMALL_MIN;
    size_t width = n % (PACKET_WORD_BITS + 1);
    uint32_t mask = width == PACKET_WORD_BITS ? UINT32_MAX : (UINT32_C(1) << width) - 1;
    uint32_t bits = draw & mask;
    float input = (float)(n % (2 * MAX_FIELD + 1)) - (float)MAX_FIELD;
    uint8_t buf[CODEC_BUFFER] = {0};
    packet_stream_t size = packet_measure();
    packet_stream_t out = packet_writer(buf, sizeof(buf));
    for (size_t i = 0; i < PASSES; i++) {
        packet_stream_t *stream = i ? &out : &size;
        CHECK(packet_bits(stream, &bits, width) == PACKET_OK);
        CHECK(packet_range(stream, &small, SMALL_MIN, SMALL_MAX) == PACKET_OK);
        CHECK(packet_varuint(stream, &number) == PACKET_OK);
        CHECK(packet_quantize(stream, &input, field) == PACKET_OK);
    }
    CHECK(size.position == out.position);
    size_t bytes = (out.position + PACKET_BYTE_BITS - 1) / PACKET_BYTE_BITS;
    packet_stream_t in = packet_reader(buf, bytes);
    uint32_t got = 0;
    float value = 0;
    CHECK(packet_bits(&in, &got, width) == PACKET_OK && got == bits);
    CHECK(packet_range(&in, &got, SMALL_MIN, SMALL_MAX) == PACKET_OK && got == small);
    CHECK(packet_varuint(&in, &got) == PACKET_OK && got == number);
    CHECK(packet_quantize(&in, &value, field) == PACKET_OK && fabsf(value - input) <= 0.025f);
    CHECK(in.position == size.position);
}

static void packet_test_codec(void)
{
    packet_quantization_t field = {.low = -MAX_FIELD, .high = MAX_FIELD, .width = FIELD_BITS};
    uint32_t seed = 1;
    for (uint32_t n = 0; n < CODEC_RUNS; n++) {
        packet_test_scalars(packet_test_draw(&seed), n, field);
    }
}

static void packet_test_errors(void)
{
    uint8_t invalid[] = {255, 255, 255, 255, 16, 128, 0};
    packet_stream_t in = packet_reader(invalid, 5);
    uint32_t got = 99;
    CHECK(packet_varuint(&in, &got) == PACKET_ERR_FORMAT && got == 99);
    in = packet_reader(invalid + 5, 2);
    CHECK(packet_varuint(&in, &got) == PACKET_ERR_FORMAT);
    in = packet_reader(invalid, 1);
    CHECK(packet_range(&in, &got, 1, 3) == PACKET_ERR_FORMAT);
    CHECK(packet_bits(&in, &got, 7) == PACKET_ERR_FORMAT);
    CHECK(packet_bits(&in, &got, PACKET_WORD_BITS + 1) == PACKET_ERR_ARG);
    in = packet_measure();
    packet_quantization_t field = {.low = -1, .high = 1, .width = PACKET_SHORT_BITS};
    float bad = NAN;
    CHECK(packet_quantize(&in, &bad, field) == PACKET_ERR_RANGE);
    got = UINT32_MAX;
    CHECK(packet_bits(&in, &got, 1) == PACKET_ERR_RANGE);
    CHECK(packet_range(&in, &got, 1, 0) == PACKET_ERR_ARG);
    CHECK(packet_range(&in, &got, 0, 1) == PACKET_ERR_RANGE);
    CHECK(packet_varuint(&in, NULL) == PACKET_ERR_ARG);
    field.width = 0;
    CHECK(packet_quantize(&in, &bad, field) == PACKET_ERR_ARG);
    CHECK(in.position == 0 && got == UINT32_MAX);
}

static void packet_test_wire(void)
{
    /* A bare little-endian header, followed by two binary bytes. */
    const uint8_t expected[] = {
        0x78, 0x56, 0x34, 0x12, 7, 0, 0x10, 0x32, 0x54, 0x76, 0xfe, 0xff,
        1, 1, 0, 4, 0, 0, 0x80, 2, 0, 0, 0xff
    };
    packet_message_t message = {.sequence = 65534, .size = 2, .data = {0, 255}};
    packet_ack_t ack = {.valid = true, .latest = 1, .bits = UINT32_C(0x80000004)};
    uint8_t wire[sizeof(expected) + 1] = {0};
    for (size_t size = 0; size <= sizeof(expected); size++) {
        memset(wire, 0x5a, sizeof(wire));
        packet_stream_t s = packet_writer(wire, size);
        packet_status_t expected_status = size == sizeof(expected) ? PACKET_OK : PACKET_ERR_SPACE;
        CHECK(packet_frame(&s, &message, &ack, ID) == expected_status);
        CHECK(wire[size] == 0x5a);
    }
    CHECK(!memcmp(wire, expected, sizeof(expected)));
    packet_stream_t in = packet_reader(expected, sizeof(expected));
    packet_message_t decoded = {0};
    packet_ack_t history = {0};
    CHECK(packet_frame(&in, &decoded, &history, ID) == PACKET_OK);
    CHECK(decoded.sequence == message.sequence && decoded.size == message.size);
    CHECK(history.valid && history.latest == ack.latest && history.bits == ack.bits);
    CHECK(!memcmp(decoded.data, message.data, message.size));
}

static void packet_test_unaligned(void)
{
    /* Three low bits, a full 32-bit field crossing four byte boundaries, then one bit. */
    const uint8_t packed[] = {0x7d, 0x6f, 0x5e, 0x4d, 0x0c};
    uint8_t wire[sizeof(packed)] = {0};
    uint32_t a = 5;
    uint32_t b = UINT32_C(0x89abcdef);
    uint32_t c = 1;
    packet_stream_t writer = packet_writer(wire, sizeof(packed));
    CHECK(packet_bits(&writer, &a, 3) == PACKET_OK);
    CHECK(packet_bits(&writer, &b, PACKET_WORD_BITS) == PACKET_OK);
    CHECK(packet_bits(&writer, &c, 1) == PACKET_OK && !memcmp(wire, packed, sizeof(packed)));
    CHECK(packet_bits(&writer, &b, 5) == PACKET_ERR_SPACE && writer.position == 36);
    packet_stream_t in = packet_reader(packed, sizeof(packed));
    uint32_t got = 0;
    CHECK(packet_bits(&in, &got, 3) == PACKET_OK && got == a);
    CHECK(packet_bits(&in, &got, PACKET_WORD_BITS) == PACKET_OK && got == b);
    CHECK(packet_bits(&in, &got, 1) == PACKET_OK && got == c);
    CHECK(packet_bits(&in, &got, 5) == PACKET_ERR_FORMAT && got == c && in.position == 36);
}

static void packet_test_frame(uint8_t *buf, packet_message_t message, packet_ack_t sent)
{
    packet_stream_t m = packet_measure();
    packet_stream_t w = packet_writer(buf, PACKET_BYTES);
    CHECK(packet_frame(&m, &message, &sent, ID) == PACKET_OK);
    CHECK(packet_frame(&w, &message, &sent, ID) == PACKET_OK);
    size_t bytes = PACKET_HEADER_BYTES + (size_t)message.size;
    CHECK(m.position == w.position && w.position == bytes * PACKET_BYTE_BITS);
    CHECK(buf[0] == 0x78 && buf[1] == 0x56 && buf[2] == 0x34 && buf[3] == 0x12);
    packet_message_t copy = {.sequence = 123};
    packet_ack_t ack = {0};
    for (size_t n = 0; n < bytes; n++) {
        packet_stream_t short_read = packet_reader(buf, n);
        CHECK(packet_frame(&short_read, &copy, &ack, ID) == PACKET_ERR_FORMAT);
        CHECK(!ack.valid && copy.sequence == 123);
    }
    packet_stream_t r = packet_reader(buf, bytes + 1);
    CHECK(packet_frame(&r, &copy, &ack, ID) == PACKET_ERR_FORMAT);
    r = packet_reader(buf, bytes);
    CHECK(packet_frame(&r, &copy, &ack, ID) == PACKET_OK);
    CHECK(ack.valid && ack.latest == sent.latest && ack.bits == sent.bits);
    CHECK(copy.size == message.size && copy.sequence == message.sequence);
    CHECK(memcmp(copy.data, message.data, message.size) == 0);
}

static void packet_test_frames(void)
{
    uint8_t buf[PACKET_BYTES + 1] = {0};
    packet_ack_t sent = {.valid = true, .latest = UINT16_MAX, .bits = UINT32_MAX};
    packet_message_t message = {.sequence = 31};
    for (uint16_t i = 0; i < PACKET_PAYLOAD; i++)
        message.data[i] = (uint8_t)i;
    for (message.size = 0; message.size <= PACKET_PAYLOAD; message.size++) {
        packet_test_frame(buf, message, sent);
    }
    static const struct {
        size_t offset;
        packet_status_t expected;
    } cases[] = {
        {.offset = 0, .expected = PACKET_ERR_IDENTITY},
        {.offset = 4, .expected = PACKET_ERR_IDENTITY},
        {.offset = 6, .expected = PACKET_ERR_IDENTITY},
        {.offset = ACK_FLAG_OFFSET, .expected = PACKET_ERR_FORMAT},
        {.offset = PACKET_HEADER_BYTES - 1, .expected = PACKET_ERR_FORMAT}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        buf[cases[i].offset] ^= 2;
        packet_stream_t reader = packet_reader(buf, PACKET_BYTES);
        CHECK(packet_frame(&reader, &message, &sent, ID) == cases[i].expected);
        buf[cases[i].offset] ^= 2;
    }
    /* A cleared flag must not hide a nonzero receipt map. */
    buf[ACK_FLAG_OFFSET] = 0;
    packet_stream_t input = packet_reader(buf, PACKET_BYTES);
    CHECK(packet_frame(&input, &message, &sent, ID) == PACKET_ERR_FORMAT);
    packet_stream_t measure = packet_measure();
    CHECK(packet_frame(&measure, NULL, &sent, ID) == PACKET_ERR_ARG);
    CHECK(packet_frame(&measure, &message, &sent, ID) == PACKET_ERR_RANGE);
}

static void packet_test_window(void)
{
    packet_test_reset(UINT16_MAX);
    packet_message_t message = {0};
    uint8_t data = 0;
    CHECK(packet_enqueue(&tx, &data, 0) == PACKET_ERR_ARG);
    CHECK(packet_enqueue(&tx, &data, PACKET_PAYLOAD + 1) == PACKET_ERR_ARG);
    for (data = 0; data < PACKET_WINDOW; data++)
        CHECK(packet_enqueue(&tx, &data, 1) == PACKET_OK);
    CHECK(packet_enqueue(&tx, &data, 1) == PACKET_FULL);
    CHECK(packet_due(&tx, &message, 0, WINDOW_RETRY_MS) && message.sequence == 65535);
    packet_ack_t future = {.valid = true, .latest = 0, .bits = 1};
    CHECK(packet_confirm(&tx, &future, 5) == 0);
    while (packet_due(&tx, &message, 0, WINDOW_RETRY_MS))
        CHECK(packet_accept(&rx, &message) && !packet_accept(&rx, &message));
    CHECK(!packet_pop(&rx, &message));
    CHECK(packet_confirm(&tx, &rx.ack, 20) == PACKET_WINDOW - 1);
    CHECK(tx.has_rtt && tx.rtt_ms == 20 && tx.retry_fraction == 0);
    CHECK(packet_enqueue(&tx, &data, 1) == PACKET_FULL);
    CHECK(!packet_due(&tx, &message, 49, WINDOW_RETRY_MS));
    CHECK(packet_due(&tx, &message, 50, WINDOW_RETRY_MS) && packet_accept(&rx, &message));
    for (data = 0; data < PACKET_WINDOW; data++)
        CHECK(packet_pop(&rx, &message) && message.data[0] == data);
    CHECK(packet_due(&tx, &message, 100, WINDOW_RETRY_MS) && !packet_accept(&rx, &message));
    CHECK(!packet_pop(&rx, &message));
    CHECK(packet_confirm(&tx, &rx.ack, 120) == 1 && tx.first == tx.next);
    CHECK(packet_confirm(&tx, &rx.ack, 121) == 0 && tx.retry_fraction > 0);
}

static void packet_test_paced(void)
{
    enum { RETRY_MS = 10, PACED_START = UINT16_MAX - PACKET_WINDOW / 2 };
    packet_test_reset(PACED_START);
    packet_message_t message = {0};
    uint64_t now = 0;
    for (uint8_t i = 0; i < PACKET_WINDOW; i++)
        CHECK(packet_enqueue(&tx, &i, 1) == PACKET_OK);
    for (uint8_t i = 0; i < PACKET_WINDOW; i++, now += RETRY_MS) {
        CHECK(packet_due(&tx, &message, now, RETRY_MS));
        CHECK(message.sequence == (uint16_t)(PACED_START + i) && message.data[0] == i);
        if (i != 1)
            CHECK(packet_accept(&rx, &message));
    }

    /* The first ack retires a prefix and leaves one hole. Its retry unblocks delivery. */
    CHECK(packet_confirm(&tx, &rx.ack, now) == PACKET_WINDOW - 1);
    uint8_t more = PACKET_WINDOW;
    CHECK(packet_enqueue(&tx, &more, 1) == PACKET_OK);
    CHECK(packet_due(&tx, &message, now, RETRY_MS) && message.sequence == PACED_START + 1);
    CHECK(packet_accept(&rx, &message));
    for (uint8_t i = 0; i < PACKET_WINDOW; i++)
        CHECK(packet_pop(&rx, &message) && message.data[0] == i);
    CHECK(packet_due(&tx, &message, now, RETRY_MS) && message.data[0] == more);
    CHECK(packet_accept(&rx, &message) && packet_pop(&rx, &message));
    CHECK(!packet_due(&tx, &message, now, RETRY_MS));
    CHECK(packet_confirm(&tx, &rx.ack, now) == 2 && tx.first == tx.next);

    packet_test_burst(now, RETRY_MS);
}

static void packet_test_burst(uint64_t now, uint32_t retry_ms)
{
    /* With room left in the batch, a selective ack prioritizes an earlier gap. */
    enum { BURST = 3 };
    packet_message_t message = {0};
    for (uint8_t i = 0; i < BURST; i++)
        CHECK(packet_enqueue(&tx, &i, 1) == PACKET_OK);
    CHECK(packet_due(&tx, &message, now, retry_ms) && message.data[0] == 0);
    CHECK(packet_due(&tx, &message, now, retry_ms) && packet_accept(&rx, &message));
    now += retry_ms;
    CHECK(packet_confirm(&tx, &rx.ack, now) == 1);
    CHECK(packet_due(&tx, &message, now, retry_ms) && message.data[0] == 0);
    CHECK(packet_accept(&rx, &message));
    CHECK(packet_due(&tx, &message, now, retry_ms) && packet_accept(&rx, &message));
    for (uint8_t i = 0; i < BURST; i++)
        CHECK(packet_pop(&rx, &message) && message.data[0] == i);
    CHECK(packet_confirm(&tx, &rx.ack, now) == BURST - 1 && tx.first == tx.next);
}

static void packet_test_reset(uint16_t start)
{
    memset(&tx, 0, sizeof(tx));
    memset(&rx, 0, sizeof(rx));
    tx.first = start;
    tx.next = start;
    rx.next = start;
}

static void packet_test_offer(packet_progress_t *progress, packet_test_endpoint_t client,
                             uint32_t now, bool paced)
{
    if (progress->queued < MESSAGES) {
        uint32_t index = progress->queued;
        uint8_t data[] = {(uint8_t)index, (uint8_t)(index >> PACKET_BYTE_BITS)};
        packet_status_t status = packet_enqueue(&tx, data, sizeof(data));
        CHECK(status == PACKET_OK || status == PACKET_FULL);
        if (status == PACKET_OK)
            progress->queued++;
    }
    packet_message_t message = {0};
    uint32_t retry_ms = paced ? STEP_MS : TEST_RETRY_MS;
    while (packet_due(&tx, &message, now, retry_ms)) {
        packet_test_send(client, ID, message, (packet_ack_t){0});
        progress->attempts++;
        if (paced)
            break;
    }
}

static void packet_test_deliver(packet_progress_t *progress, packet_test_endpoint_t server,
                                const net_event_t *event)
{
    packet_stream_t stream = packet_reader(event->bytes, event->size);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    CHECK(packet_frame(&stream, &message, &ack, ID) == PACKET_OK && message.size == 2);
    uint16_t sequence = message.sequence;
    if (packet_record(&progress->latest, sequence) && progress->latest.latest == sequence) {
        CHECK(!progress->unreliable || packet_is_newer(sequence, progress->previous));
        progress->previous = sequence;
        progress->unreliable++;
    }
    bool fresh = (uint16_t)(sequence - rx.next) < PACKET_WINDOW &&
                 !packet_is_acked(&rx.ack, sequence);
    CHECK(packet_accept(&rx, &message) == fresh);
    packet_test_send(server, ID, (packet_message_t){0}, rx.ack);
    while (packet_pop(&rx, &message)) {
        CHECK(message.data[0] == (uint8_t)progress->delivered);
        CHECK(message.data[1] == (uint8_t)(progress->delivered >> PACKET_BYTE_BITS));
        progress->delivered++;
    }
}

static void packet_test_receive(packet_progress_t *progress, packet_test_endpoint_t server)
{
    net_event_t event = {0};
    while (packet_test_poll(server.net, &event)) {
        packet_test_deliver(progress, server, &event);
    }
}

static void packet_test_loop(uint32_t loss, bool disorder, bool paced)
{
    net_loop_config_t config = packet_test_config(TEST_SEED, loss, disorder);
    packet_test_endpoint_t ends[TEST_SIDES] = {0};
    packet_test_open(ends, &config);
    packet_test_reset(START_SEQUENCE);
    packet_progress_t progress = {0};
    for (uint32_t now = 0; now < TIMEOUT_MS; now += STEP_MS) {
        if (progress.queued == MESSAGES && tx.first == tx.next)
            break;
        packet_test_offer(&progress, ends[TEST_CLIENT], now, paced);
        packet_test_receive(&progress, ends[TEST_SERVER]);
        packet_test_confirm(&tx, ends[TEST_CLIENT].net, ID, now);
        CHECK(net_loop_advance(ends[TEST_CLIENT].net, STEP_MS) == NET_OK);
    }
    CHECK(progress.delivered == MESSAGES && progress.queued == MESSAGES && tx.first == tx.next);
    CHECK(progress.unreliable > 0 && progress.unreliable <= MESSAGES);
    CHECK(disorder || (tx.has_rtt && tx.rtt_ms == 10 && progress.unreliable == MESSAGES));
    if (paced && !disorder)
        CHECK(progress.attempts <= progress.queued + PACKET_WINDOW);
    printf("%s loss %u%%, disorder %d, ordered %u, attempts %u, newest %u, RTT %.2f ms\n",
           paced ? "paced" : "drain", (unsigned)(loss / TEST_PERCENT), (int)disorder,
           (unsigned)progress.delivered, (unsigned)progress.attempts,
           (unsigned)progress.unreliable, tx.rtt_ms);
    net_destroy(ends[TEST_CLIENT].net);
    net_destroy(ends[TEST_SERVER].net);
}
