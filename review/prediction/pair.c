/* Exchange actual predicted-player command and state snapshots between two compilers. */
#include "player.c"

enum { HEX_CHARS = 2, BITS = 4, NIBBLE_MASK = 15 };
static char encoded[HEX_CHARS * NET_DATAGRAM_BYTES + 1];
static uint8_t storage[NET_DATAGRAM_BYTES];

/* Format in-process test data without converting any floats to text. */
static const char *hex_text(size_t bytes);
/* Parse one complete line of hex bytes produced by the sibling test process. */
static size_t hex_input(const char *text);

static const char *hex_text(size_t bytes)
{
    static const char digits[] = "0123456789abcdef";
    CHECK(bytes <= sizeof(storage));
    for (size_t i = 0; i < bytes; ++i) {
        encoded[i * HEX_CHARS] = digits[storage[i] >> BITS];
        encoded[i * HEX_CHARS + 1] = digits[storage[i] & NIBBLE_MASK];
    }
    encoded[bytes * HEX_CHARS] = 0;
    return encoded;
}

static size_t hex_input(const char *text)
{
    size_t chars = strcspn(text,"\r\n");
    CHECK(chars && chars % HEX_CHARS == 0 && chars / HEX_CHARS <= sizeof(storage));
    for (size_t i = 0; i < chars / HEX_CHARS; ++i) {
        unsigned byte = 0;
        CHECK(sscanf(text + i * HEX_CHARS, "%2x", &byte) == 1);
        storage[i] = (uint8_t)byte;
    }
    return chars / HEX_CHARS;
}


#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
static unsigned accepted, stale, mismatches, first_divergence, correction_tick;
static double worst, peak, residual;
static uint64_t last_corrections;

EMSCRIPTEN_KEEPALIVE void dual_start(double threshold)
{
    start(threshold);
    accepted = stale = mismatches = first_divergence = correction_tick = 0;
    worst = peak = residual = 0;
    last_corrections = 0;
}

/* Push until the scripted last tick. Repeat the trailing datagram to cover losses. */
EMSCRIPTEN_KEEPALIVE const char *dual_step(unsigned frame)
{
    if (frame <= STEPS) {
        prediction_command_t cmd = command(frame);
        CHECK(prediction_push(&client, cmd) == PREDICTION_OK);
        CHECK(control_restore(&local.control, &live.saved) == CONTROL_OK);
    }
    prediction_output_t out = {.bytes = storage, .capacity = sizeof(storage)};
    size_t size = 0;
    CHECK(prediction_pack(&client, out, &size, COPIES) == PREDICTION_OK && size);
    return hex_text(size);
}

/* Compare the unique acknowledged command before any reconciliation rewrites its ring entry. */
EMSCRIPTEN_KEEPALIVE void dual_receive(const char *text)
{
    size_t size = hex_input(text);
    CHECK(size == REPLY);
    player_t authority = {0};
    const uint8_t *row = storage + SNAPSHOT_HEADER_BYTES;
    CHECK(unpack(row, &authority));
    player_t sampled = {0};
    memcpy(&sampled, client.entries[authority.ack % PREDICTION_WINDOW].state, sizeof(sampled));
    if (!receive(storage, size)) {
        ++stale;
        return;
    }
    ++accepted;
    double error = difference((const uint8_t *)&sampled, &authority, NULL);
    uint8_t predicted[ROW] = {0};
    record(predicted, sampled);
    if (memcmp(predicted, row, ROW)) {
        if (!first_divergence)
            first_divergence = (uint16_t)(authority.ack - (uint16_t)START);
        ++mismatches;
    }
    worst = fmax(worst, error);
}

EMSCRIPTEN_KEEPALIVE void dual_draw(unsigned frame)
{
    bool corrected = last_corrections != client.corrections;
    if (corrected) correction_tick = frame;
    peak = fmax(peak, present(corrected));
    residual = vec_length(offset.value);
    last_corrections = client.corrections;
}

EMSCRIPTEN_KEEPALIVE double dual_read(unsigned i)
{
    double stats[] = {accepted, stale, mismatches, first_divergence, worst, peak,
                      (double)client.corrections, (double)client.replayed,
                      correction_tick, client.total_error, residual};
    CHECK(i < sizeof(stats) / sizeof(stats[0]));
    return stats[i];
}

EMSCRIPTEN_KEEPALIVE void dual_finish(void)
{
    CHECK(client.acknowledged == (uint16_t)(START + STEPS));
    CHECK(client.latest == client.acknowledged);
    finish();
}
#else
/* The native process runs BOTH loopback endpoints. The Node parent exchanges their exact
 * wire datagrams over pipes with no float conversions in the scripting language. */
static net_t *peers[2];
static net_event_t a, b, message;
static unsigned arrived, old;
static void accept_commands(void);
static void produce(unsigned tick, bool impulse);
static void relay(void);

static void accept_commands(void)
{
    char line[sizeof(encoded) + 2] = {0};
    CHECK(fgets(line, sizeof(line), stdin) != NULL);
    size_t bytes = hex_input(line);
    CHECK(net_send(peers[0], a.peer, storage, bytes) == NET_OK);
}

static void produce(unsigned tick, bool impulse)
{
    prediction_command_t cmd = {0};
    prediction_command_t expected = command(tick);
    CHECK(prediction_buffer_take(&server, &cmd) == PREDICTION_OK);
    CHECK(cmd.tick == expected.tick && cmd.forward == expected.forward &&
          cmd.strafe == expected.strafe && cmd.buttons == expected.buttons &&
          cmd.pitch == expected.pitch && cmd.yaw == expected.yaw);
    advance(&host, &actual, &cmd, impulse && tick == IMPULSE);
    compare(&host, actual, tick);
}

static void relay(void)
{
    net_status_t status;
    while ((status = net_poll(peers[0], &message)) == NET_OK) {
        CHECK(message.kind == NET_DATAGRAM && message.size == REPLY);
        memcpy(storage, message.bytes, message.size);
        puts(hex_text(message.size));
    }
    CHECK(status == NET_EMPTY);
    puts(".");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    int profile = atoi(argv[1]);
    bool impulse = atoi(argv[2]) != 0;
    net_loop_config_t config = {.seed = 321};
    if (profile)
        config = (net_loop_config_t){.seed = 321, .delay_ms = 200, .loss = 500};
    if (profile == 2)
        config = (net_loop_config_t){.seed = 739, .delay_ms = 200, .loss = 500, .duplicate = 2500,
                                     .jitter_ms = 12, .reorder = 3000, .reorder_ms = 35};
    start(0);
    baseline(impulse);
    CHECK(net_loop_create(peers, &config) == NET_OK);
    CHECK(net_poll(peers[0], &a) == NET_OK && a.kind == NET_CONNECTED);
    CHECK(net_poll(peers[1], &b) == NET_OK && b.kind == NET_CONNECTED);
    unsigned bound = config.delay_ms + config.jitter_ms + config.reorder_ms;
    unsigned latency = (bound * HZ + SECOND_MS - 1) / SECOND_MS;
    unsigned tail = config.loss ? COPIES - 1 : 0;
    unsigned wait = latency + tail;
    printf("%d %u %u %zu\n", STEPS, tail, wait, (size_t)REPLY);
    fflush(stdout);
    for (unsigned frame = 1; frame <= STEPS + wait + latency + tail; ++frame) {
        if (frame <= STEPS + tail)
            accept_commands();
        net_status_t status;
        while ((status = net_poll(peers[1], &message)) == NET_OK) {
            CHECK(message.kind == NET_DATAGRAM);
            ++arrived;
            prediction_status_t result = prediction_buffer_receive(&server, message.bytes,
                                                                    message.size);
            CHECK(result == PREDICTION_OK || result == PREDICTION_STALE);
            old += result == PREDICTION_STALE;
        }
        CHECK(status == NET_EMPTY);
        if (frame > wait && frame <= STEPS + wait)
            produce(frame - wait, impulse);
        if (frame > wait && frame <= STEPS + wait + tail) {
            size_t bytes = encode(storage, START + frame - wait);
            CHECK(net_send(peers[1], b.peer, storage, bytes) == NET_OK);
        }
        relay();
        unsigned ms = frame * SECOND_MS / HZ - (frame - 1) * SECOND_MS / HZ;
        CHECK(net_loop_advance(peers[0], ms) == NET_OK);
    }
    CHECK(!server.missing && !server.repeats);
    if (profile == 1) CHECK(arrived < STEPS + tail);
    if (profile == 2) CHECK(old > 0);
    fprintf(stderr,"authority profile=%d delay=%u seed=%u wait=%u received=%u stale=%u "
                   "applied=%d repeats=0 hash=%016" PRIx64 "\n",profile,config.delay_ms,
                   config.seed,wait,arrived,old,STEPS,proof[STEPS].hash);
    net_destroy(peers[0]);
    net_destroy(peers[1]);
    finish();
    return EXIT_SUCCESS;
}
#endif
