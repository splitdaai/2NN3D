/* Fixed-size local prediction history and ordered server input buffering. */
#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/prediction.h"

enum {
    PREDICTION_BYTE_BITS = 8,
    PREDICTION_WORD_BITS = PREDICTION_BYTE_BITS * PREDICTION_PAIR_BYTES,
    PREDICTION_TICK_SPACE = UINT16_MAX + 1,
    PREDICTION_HALF_RANGE = PREDICTION_TICK_SPACE / 2,
    PREDICTION_COUNT = PREDICTION_PAIR_BYTES,
    PREDICTION_WIDTH = PREDICTION_COUNT + 1,
    PREDICTION_STRAFE = PREDICTION_PAIR_BYTES,
    PREDICTION_YAW = PREDICTION_AXIS_BYTES,
    PREDICTION_PITCH = PREDICTION_YAW + PREDICTION_PAIR_BYTES,
    PREDICTION_LOW = PREDICTION_YAW + PREDICTION_LOOK_BYTES,
    PREDICTION_HIGH = PREDICTION_LOW + PREDICTION_PAIR_BYTES
};
_Static_assert(PREDICTION_WIDTH + 1 == PREDICTION_HEADER_BYTES, "Check command header layout");
_Static_assert(PREDICTION_HIGH + PREDICTION_PAIR_BYTES == PREDICTION_BASE_BYTES,
               "Check input field offsets");
_Static_assert(UINT16_MAX % PREDICTION_WINDOW == PREDICTION_WINDOW - 1,
               "The ring must divide the tick space");
_Static_assert((size_t)PREDICTION_WINDOW < PREDICTION_HALF_RANGE, "Tick distance is unambiguous");
_Static_assert(PREDICTION_WINDOW - 1 <= UINT8_MAX, "A count must fit one byte");
_Static_assert(PREDICTION_USER_BYTES <= UINT8_MAX, "A width must fit one byte");

/* Return forward distance modulo the tick space. */
static size_t prediction_distance(uint16_t from, uint16_t to);
/* Clamp an untrusted signed axis before either side simulates it. */
static int32_t prediction_clamp_axis(int32_t value);
/* Run one retained input and refresh its resulting state. */
static void prediction_simulate(prediction_t *client, prediction_entry_t *entry);
/* Apply one authoritative correction at ack before replaying its bounded suffix. */
static void prediction_replay(prediction_t *client, uint16_t ack, const void *authority,
                              double error);
/* Read one little-endian unsigned integer from two available bytes. */
static uint16_t prediction_read_pair(const uint8_t *p);
/* Store one little-endian unsigned integer in two available bytes. */
static void prediction_write_pair(uint8_t *p, uint16_t value);
/* Interpret a two's complement pair without a narrowing signed conversion. */
static int16_t prediction_read_signed(const uint8_t *p);
/* Locate the input an age in ticks before the latest pending input. */
static const prediction_command_t *prediction_pending(const prediction_t *client, size_t age);
/* Measure the nonzero prefix needed by count pending inputs of a borrowed live client. */
static size_t prediction_user_width(const prediction_t *client, size_t count);
/* Ignore trailing zeros in the required borrowed user bytes down to the running width. */
static size_t prediction_trim_tail(const uint8_t *user, size_t width);
/* Write a command to borrowed space for one complete record. Both pointers are required. */
static void prediction_write_record(uint8_t *record, const prediction_command_t *command,
                                    size_t width);

/* Decode the validated command for the first arrival at this tick. */
static void prediction_read_record(prediction_command_t *command, uint16_t tick,
                                   const uint8_t *record, size_t width);

prediction_status_t prediction_init(prediction_t *client, const prediction_config_t *config,
                                    uint16_t last_tick)
{
    if (!client || !config || !config->state || !config->bytes ||
        config->bytes > PREDICTION_STATE_BYTES || !config->step || !config->error ||
        !isfinite(config->threshold) || config->threshold < 0)
        return PREDICTION_ERR_ARG;
    prediction_config_t copy = *config;
    *client = (prediction_t){.config = copy, .latest = last_tick, .acknowledged = last_tick};
    memcpy(client->entries[last_tick % PREDICTION_WINDOW].state, copy.state, copy.bytes);
    return PREDICTION_OK;
}

prediction_status_t prediction_push(prediction_t *client, prediction_command_t command)
{
    if (!client || !client->config.step)
        return PREDICTION_ERR_ARG;
    size_t gap = prediction_distance(client->latest, command.tick);
    if (!gap || gap >= PREDICTION_HALF_RANGE)
        return PREDICTION_STALE;
    if (gap > 1)
        return PREDICTION_FUTURE;
    if (prediction_distance(client->acknowledged, command.tick) >= PREDICTION_WINDOW)
        return PREDICTION_FULL;

    command.forward = prediction_clamp_axis(command.forward);
    command.strafe = prediction_clamp_axis(command.strafe);
    prediction_entry_t *entry = &client->entries[command.tick % PREDICTION_WINDOW];
    entry->command = command;
    prediction_simulate(client, entry);
    client->latest = command.tick;
    return PREDICTION_OK;
}

size_t prediction_recent(const prediction_t *client, prediction_command_t *out, size_t capacity)
{
    if (!client || !client->config.step || !out)
        return 0;
    size_t n = prediction_distance(client->acknowledged, client->latest);
    if (n > capacity)
        n = capacity;
    for (size_t i = 0; i < n; ++i) {
        out[i] = *prediction_pending(client, i);
    }
    return n;
}

prediction_status_t prediction_reconcile(prediction_t *client, uint16_t snapshot, uint16_t ack,
                                         const void *authority)
{
    if (!client || !client->config.error || !authority)
        return PREDICTION_ERR_ARG;
    size_t age = prediction_distance(client->snapshot, snapshot);
    size_t accepted = prediction_distance(client->acknowledged, ack);
    if ((client->has_snapshot && (!age || age >= PREDICTION_HALF_RANGE)) ||
        accepted >= PREDICTION_HALF_RANGE)
        return PREDICTION_STALE;
    if (accepted > prediction_distance(client->acknowledged, client->latest))
        return PREDICTION_FUTURE;

    const prediction_config_t *config = &client->config;
    const uint8_t *saved = client->entries[ack % PREDICTION_WINDOW].state;
    double error = config->error(saved, authority, config->context);
    if (!isfinite(error) || error < 0)
        return PREDICTION_ERR_ARG;
    if (error > config->threshold)
        prediction_replay(client, ack, authority, error);
    client->acknowledged = ack;
    client->has_snapshot = true;
    client->snapshot = snapshot;
    return PREDICTION_OK;
}

prediction_status_t prediction_buffer_init(prediction_buffer_t *buffer, uint16_t last_tick,
                                           uint32_t hold)
{
    if (!buffer || hold > PREDICTION_WINDOW)
        return PREDICTION_ERR_ARG;
    *buffer = (prediction_buffer_t){.last = last_tick, .hold = hold};
    return PREDICTION_OK;
}

prediction_status_t prediction_buffer_put(prediction_buffer_t *buffer,
                                          prediction_command_t command)
{
    if (!buffer)
        return PREDICTION_ERR_ARG;
    size_t gap = prediction_distance(buffer->last, command.tick);
    if (!gap || gap >= PREDICTION_HALF_RANGE)
        return PREDICTION_STALE;
    if (gap > PREDICTION_WINDOW)
        return PREDICTION_FUTURE;
    size_t index = command.tick % PREDICTION_WINDOW;
    if (buffer->present[index])
        return PREDICTION_STALE;
    command.forward = prediction_clamp_axis(command.forward);
    command.strafe = prediction_clamp_axis(command.strafe);
    buffer->queue[index] = command;
    buffer->present[index] = true;
    return PREDICTION_OK;
}

prediction_status_t prediction_buffer_take(prediction_buffer_t *buffer, prediction_command_t *out)
{
    if (!buffer || !out)
        return PREDICTION_ERR_ARG;
    buffer->last++;
    size_t index = buffer->last % PREDICTION_WINDOW;
    buffer->synthesized = !buffer->present[index];
    if (!buffer->synthesized) {
        buffer->previous = buffer->queue[index];
        buffer->present[index] = false;
        buffer->remaining = buffer->hold;
    } else {
        buffer->missing++;
        if (buffer->remaining) {
            buffer->remaining--;
            buffer->repeats++;
        } else {
            buffer->previous = (prediction_command_t){0};
        }
    }
    *out = buffer->previous;
    out->tick = buffer->last;
    return PREDICTION_OK;
}

prediction_status_t prediction_pack(const prediction_t *client, prediction_output_t output,
                                    size_t *size, size_t limit)
{
    if (!client || !client->config.step || !output.bytes || !size || !limit)
        return PREDICTION_ERR_ARG;
    const size_t available = prediction_distance(client->acknowledged, client->latest);
    if (!available) {
        *size = 0;
        return PREDICTION_OK;
    }
    const size_t count = available < limit ? available : limit;
    const size_t width = prediction_user_width(client, count);
    const size_t stride = PREDICTION_BASE_BYTES + width;
    const size_t bytes = PREDICTION_HEADER_BYTES + count * stride;
    if (bytes > output.capacity)
        return PREDICTION_FULL;

    prediction_write_pair(output.bytes, client->latest);
    output.bytes[PREDICTION_COUNT] = (uint8_t)count;
    output.bytes[PREDICTION_WIDTH] = (uint8_t)width;
    uint8_t *record = output.bytes + PREDICTION_HEADER_BYTES;
    for (size_t i = 0; i < count; ++i) {
        prediction_write_record(record, prediction_pending(client, i), width);
        record += stride;
    }
    *size = bytes;
    return PREDICTION_OK;
}

prediction_status_t prediction_buffer_receive(prediction_buffer_t *buffer,
                                              const uint8_t *src, size_t size)
{
    if (!buffer || !src || size < PREDICTION_HEADER_BYTES)
        return PREDICTION_ERR_ARG;
    const size_t count = src[PREDICTION_COUNT];
    const size_t width = src[PREDICTION_WIDTH];
    size_t stride = PREDICTION_BASE_BYTES + width;
    if (!count || count >= PREDICTION_WINDOW || width > PREDICTION_USER_BYTES ||
        size != PREDICTION_HEADER_BYTES + count * stride)
        return PREDICTION_ERR_ARG;
    uint16_t newest = prediction_read_pair(src);
    size_t gap = prediction_distance(buffer->last, newest);
    if (!gap || gap >= PREDICTION_HALF_RANGE)
        return PREDICTION_STALE;
    if (gap > PREDICTION_WINDOW)
        return PREDICTION_FUTURE;
    const size_t pending_count = count < gap ? count : gap;
    const uint8_t *record = src + PREDICTION_HEADER_BYTES;
    prediction_status_t status = PREDICTION_STALE;
    for (size_t i = 0; i < pending_count; ++i, record += stride) {
        /* The validated window maps each candidate tick to a distinct slot. */
        uint16_t tick = (uint16_t)(newest - i);
        size_t index = tick % PREDICTION_WINDOW;
        if (buffer->present[index])
            continue;
        prediction_read_record(&buffer->queue[index], tick, record, width);
        buffer->present[index] = true;
        status = PREDICTION_OK;
    }
    return status;
}

prediction_status_t prediction_sample(prediction_stats_t *stats, const prediction_t *client,
                                      const prediction_buffer_t *server, double elapsed_s)
{
    if (!stats || (!client && !server) || !isfinite(elapsed_s) || elapsed_s <= 0)
        return PREDICTION_ERR_ARG;
    /* Server-only reads must not discard the client's last sampled totals. */
    uint64_t corrections = client ? client->corrections : stats->corrections;
    double total = client ? client->total_error : stats->total_error;
    if (!isfinite(total) || corrections < stats->corrections || total < stats->total_error)
        return PREDICTION_ERR_ARG;
    double count = (double)(corrections - stats->corrections);
    double rate = count / elapsed_s;
    if (!isfinite(rate))
        return PREDICTION_ERR_ARG;
    stats->mean_error = count > 0 ? (total - stats->total_error) / count : 0;
    stats->corrections_per_s = rate;
    stats->corrections = corrections;
    stats->total_error = total;
    stats->repeats = server ? server->repeats : 0;
    stats->has_client = client != NULL;
    stats->has_server = server != NULL;
    return PREDICTION_OK;
}

static size_t prediction_distance(uint16_t from, uint16_t to)
{
    return (uint16_t)(to - from);
}

static int32_t prediction_clamp_axis(int32_t value)
{
    if (value > PREDICTION_AXIS_MAX)
        return PREDICTION_AXIS_MAX;
    if (value < -PREDICTION_AXIS_MAX)
        return -PREDICTION_AXIS_MAX;
    return value;
}

static void prediction_simulate(prediction_t *client, prediction_entry_t *entry)
{
    const prediction_config_t *config = &client->config;
    assert(entry && config->step && config->state);
    assert(config->bytes > 0 && config->bytes <= sizeof(entry->state));
    config->step(config->state, &entry->command, config->context);
    memcpy(entry->state, config->state, config->bytes);
}

static void prediction_replay(prediction_t *client, uint16_t ack, const void *authority,
                              double error)
{
    const prediction_config_t *config = &client->config;
    const size_t count = prediction_distance(ack, client->latest);
    assert(count < PREDICTION_WINDOW);
    assert(error > config->threshold && isfinite(error));
    memcpy(client->entries[ack % PREDICTION_WINDOW].state, authority, config->bytes);
    memcpy(config->state, authority, config->bytes);
    client->corrections++;
    client->total_error += error;
    for (size_t i = 0; i < count; ++i) {
        uint16_t tick = (uint16_t)(ack + 1 + i);
        prediction_simulate(client, &client->entries[tick % PREDICTION_WINDOW]);
        client->replayed++;
    }
}

static uint16_t prediction_read_pair(const uint8_t *p)
{
    assert(p);
    return (uint16_t)(p[0] | ((uint16_t)p[1] << PREDICTION_BYTE_BITS));
}

static void prediction_write_pair(uint8_t *p, uint16_t value)
{
    assert(p);
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> PREDICTION_BYTE_BITS);
}

static int16_t prediction_read_signed(const uint8_t *p)
{
    int32_t value = prediction_read_pair(p);
    return (int16_t)(value < PREDICTION_HALF_RANGE ? value : value - PREDICTION_TICK_SPACE);
}

static const prediction_command_t *prediction_pending(const prediction_t *client, size_t age)
{
    assert(client && age < PREDICTION_WINDOW);
    uint16_t tick = (uint16_t)(client->latest - age);
    return &client->entries[tick % PREDICTION_WINDOW].command;
}

static size_t prediction_user_width(const prediction_t *client, size_t count)
{
    assert(client);
    assert(count && count < PREDICTION_WINDOW);
    size_t width = 0;
    for (size_t i = 0; i < count && width < PREDICTION_USER_BYTES; ++i) {
        const prediction_command_t *command = prediction_pending(client, i);
        width = prediction_trim_tail(command->user, width);
    }
    return width;
}

static size_t prediction_trim_tail(const uint8_t *user, size_t width)
{
    assert(user);
    assert(width < PREDICTION_USER_BYTES);
    size_t end = PREDICTION_USER_BYTES;
    /* Skip zero tails a word at a time, independent of alignment and byte order. */
    while (end >= width + sizeof(uint64_t)) {
        uint64_t tail = 0;
        memcpy(&tail, user + end - sizeof(tail), sizeof(tail));
        if (tail)
            break;
        end -= sizeof(tail);
    }
    while (end > width && !user[end - 1]) {
        --end;
    }
    return end;
}

static void prediction_write_record(uint8_t *record, const prediction_command_t *command,
                                    size_t width)
{
    assert(record && command);
    assert(width <= PREDICTION_USER_BYTES);
    prediction_write_pair(record, (uint16_t)command->forward);
    prediction_write_pair(record + PREDICTION_STRAFE, (uint16_t)command->strafe);
    prediction_write_pair(record + PREDICTION_YAW, (uint16_t)command->yaw);
    prediction_write_pair(record + PREDICTION_PITCH, (uint16_t)command->pitch);
    prediction_write_pair(record + PREDICTION_LOW, (uint16_t)command->buttons);
    uint16_t high = (uint16_t)(command->buttons >> PREDICTION_WORD_BITS);
    prediction_write_pair(record + PREDICTION_HIGH, high);
    memcpy(record + PREDICTION_BASE_BYTES, command->user, width);
}

static void prediction_read_record(prediction_command_t *command, uint16_t tick,
                                   const uint8_t *record, size_t width)
{
    assert(command && record);
    assert(width <= PREDICTION_USER_BYTES);
    command->tick = tick;
    command->forward = prediction_clamp_axis(prediction_read_signed(record));
    command->strafe = prediction_clamp_axis(prediction_read_signed(record + PREDICTION_STRAFE));
    command->yaw = prediction_read_signed(record + PREDICTION_YAW);
    command->pitch = prediction_read_signed(record + PREDICTION_PITCH);
    uint32_t high = prediction_read_pair(record + PREDICTION_HIGH);
    uint32_t low = prediction_read_pair(record + PREDICTION_LOW);
    command->buttons = low | (high << PREDICTION_WORD_BITS);
    memset(command->user, 0, sizeof(command->user));
    if (width)
        memcpy(command->user, record + PREDICTION_BASE_BYTES, width);
}
