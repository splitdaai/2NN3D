#ifndef NN_PREDICTION_H
#define NN_PREDICTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Local storage per prediction tick. All callers must use the same capacity. */
#ifndef NN3D_PREDICTION_STATE_BYTES
#define NN3D_PREDICTION_STATE_BYTES 256
#endif

enum {
    PREDICTION_WINDOW = 64,
    PREDICTION_STATE_BYTES = NN3D_PREDICTION_STATE_BYTES,
    PREDICTION_USER_BYTES = 16,
    PREDICTION_AXIS_MAX = 32767,
    PREDICTION_PAIR_BYTES = 2,
    PREDICTION_HEADER_BYTES = PREDICTION_PAIR_BYTES + 1 + 1, /* tick, count, user width */
    PREDICTION_AXIS_BYTES = PREDICTION_PAIR_BYTES + PREDICTION_PAIR_BYTES,
    PREDICTION_LOOK_BYTES = PREDICTION_PAIR_BYTES + PREDICTION_PAIR_BYTES,
    PREDICTION_BUTTON_BYTES = PREDICTION_PAIR_BYTES + PREDICTION_PAIR_BYTES,
    PREDICTION_BASE_BYTES = PREDICTION_AXIS_BYTES + PREDICTION_LOOK_BYTES + PREDICTION_BUTTON_BYTES,
    PREDICTION_COMMAND_BYTES = PREDICTION_BASE_BYTES + PREDICTION_USER_BYTES
};

typedef enum {
    PREDICTION_OK = 0,
    PREDICTION_ERR_ARG,
    PREDICTION_STALE,
    PREDICTION_FUTURE,
    PREDICTION_FULL
} prediction_status_t;

/* Local representation only. Serialize fields explicitly for the wire. Axes are
 * signed fixed point. Buttons are held state. The game validates buttons, look
 * units and extra payload. Put one-shot presses in user and gate them on receipt. */
typedef struct {
    uint16_t tick;
    int32_t forward;
    int32_t strafe;
    int16_t yaw;
    int16_t pitch;
    uint32_t buttons;
    uint8_t user[PREDICTION_USER_BYTES];
} prediction_command_t;

/* One deterministic fixed step. Mutate only state. Keep one-shot effects and local
 * pauses in presentation, since a correction can invoke this callback again. */
typedef void (*prediction_step_fn)(void *state, const prediction_command_t *command,
                                   const void *context);
/* The saved bytes need not be aligned. Use memcpy into a local typed value.
 * Return a finite nonnegative distance in the same units as threshold. */
typedef double (*prediction_error_fn)(const uint8_t *saved, const void *authority,
                                      const void *context);

/* Callback exception. A game can predict several entity types in one process. Each
 * client borrows its own deterministic step and error metric for the entire session.
 * A global dispatch table would force core to know the game's entity types. */
typedef struct {
    void *state;
    size_t bytes;
    const void *context;
    prediction_step_fn step;
    prediction_error_fn error;
    double threshold;
} prediction_config_t;

typedef struct {
    prediction_command_t command;
    uint8_t state[PREDICTION_STATE_BYTES];
} prediction_entry_t;

/* One ring slot retains the acknowledged state. The rest hold pending inputs. */
typedef struct {
    prediction_config_t config;
    prediction_entry_t entries[PREDICTION_WINDOW];
    uint16_t latest;
    uint16_t acknowledged;
    uint16_t snapshot;
    bool has_snapshot;
    uint64_t corrections;
    uint64_t replayed;
    double total_error;
} prediction_t;

typedef struct {
    prediction_command_t queue[PREDICTION_WINDOW];
    prediction_command_t previous;
    bool present[PREDICTION_WINDOW];
    uint16_t last;
    bool synthesized; /* The last take returned a repeated or neutral command. */
    uint32_t hold;
    uint32_t remaining;
    uint64_t repeats;
    uint64_t missing;
} prediction_buffer_t;

/* Borrow capacity writable bytes for one call. Do not overlap client or size. */
typedef struct {
    uint8_t *bytes;
    size_t capacity;
} prediction_output_t;

typedef struct {
    double corrections_per_s;
    double mean_error;
    uint64_t corrections;
    uint64_t repeats;
    double total_error;
    bool has_client;
    bool has_server;
} prediction_stats_t;

/* Initialize or resync from a complete, byte-copyable game state after last_tick.
 * State and context remain caller-owned and separate from this object. No teardown.
 * Keep sequence spans below half the uint16_t range. */
prediction_status_t prediction_init(prediction_t *client, const prediction_config_t *config,
                                    uint16_t last_tick);

/* Apply exactly the next input now. FULL leaves everything intact. Wait for an
 * acknowledgment or resync from an authoritative state before advancing further. */
prediction_status_t prediction_push(prediction_t *client, prediction_command_t command);

/* Copy up to capacity pending commands, newest first, for redundant delivery. */
size_t prediction_recent(const prediction_t *client, prediction_command_t *out, size_t capacity);

/* Compare at ack, the last input tick simulated by the server. A newer server
 * snapshot can carry the same ack. Above threshold, replace that state and replay
 * every pending input. Authority must not alias the prediction object or live state. */
prediction_status_t prediction_reconcile(prediction_t *client, uint16_t snapshot, uint16_t ack,
                                         const void *authority);

/* Initialize a server-side input buffer per player. Hold is in fixed steps. */
prediction_status_t prediction_buffer_init(prediction_buffer_t *buffer, uint16_t last_tick,
                                           uint32_t hold);

/* Cache one of the next PREDICTION_WINDOW inputs. First arrival wins. */
prediction_status_t prediction_buffer_put(prediction_buffer_t *buffer,
                                          prediction_command_t command);

/* Consume the next tick after a game-chosen startup delay. A missing input uses
 * the previous command for at most hold ticks, then zeroes. Acknowledge out->tick,
 * including synthesized ticks. Late inputs for them are stale. After a successful
 * take, apply one-shot fields only when !buffer->synthesized. Repeated commands
 * preserve every payload byte. Clear relative deltas, including yaw or pitch
 * when used as deltas, before applying a repeated command. */
prediction_status_t prediction_buffer_take(prediction_buffer_t *buffer, prediction_command_t *out);

/* Encode up to limit pending inputs, newest first. No padding or position data.
 * The little-endian header holds newest tick (u16), count (u8) and user width (u8).
 * Each record holds signed 16-bit axes, yaw and pitch, u32 buttons, then that
 * many user bytes. Omitted trailing bytes are zero. The caller frames the packet.
 * Require an initialized client, nonnull output.bytes and size, and a nonzero limit.
 * With no pending input, size is zero. ERR_ARG and FULL leave both outputs untouched. */
prediction_status_t prediction_pack(const prediction_t *client, prediction_output_t output,
                                    size_t *size, size_t limit);

/* Validate the complete datagram before queuing anything. The newest tick must
 * be in the next window. Old and duplicate records are ignored. STALE means no
 * new tick was queued. Validate game-defined fields before applying an input. */
prediction_status_t prediction_buffer_receive(prediction_buffer_t *buffer,
                                              const uint8_t *src, size_t size);

/* Zero the sample at session start or after resync. The rate and mean describe
 * corrections since the previous client sample. Pass the elapsed seconds since
 * that sample when resuming. Repeats are the server's running total.
 * Pass NULL for an absent side. Availability distinguishes missing data from zero.
 * No clock is read. An invalid interval leaves the previous sample intact. */
prediction_status_t prediction_sample(prediction_stats_t *stats, const prediction_t *client,
                                      const prediction_buffer_t *server, double elapsed_s);

#endif
