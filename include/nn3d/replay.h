#ifndef NN_REPLAY_H
#define NN_REPLAY_H

#include <stdint.h>

#include "nn3d/input.h"
#include "nn3d/physics.h"

typedef enum {
    REPLAY_OK = 0,
    REPLAY_ERR_ARG,
    REPLAY_ERR_CAPACITY,
    REPLAY_ERR_FORMAT,
    REPLAY_ERR_FILE,
    REPLAY_ERR_SCENE
} replay_status_t;

/* Absolute yaw and pitch in radians passed to the simulation before this step. */
typedef struct {
    float yaw_rad;
    float pitch_rad;
} replay_look_t;

typedef struct {
    float axes[INPUT_MAX_ACTIONS];
    uint32_t pressed; /* Action i uses bit i. */
    replay_look_t look;
} replay_step_t;

typedef struct {
    float step_s;
    uint32_t actions;
} replay_config_t;

/* Borrowed outputs for one playback step. */
typedef struct {
    input_t *input;
    replay_look_t *look;
} replay_output_t;

/* Borrowed action IDs in recorded slot order. */
typedef struct {
    const uint32_t *actions;
    size_t count;
} replay_map_t;

/* Borrows storage for capacity steps. Only steps below count are committed. */
typedef struct {
    replay_step_t *steps;
    size_t capacity;
    size_t count;
    replay_config_t config;
    uint32_t pending_presses;
} replay_t;

/* Starts an empty recording in caller storage. Requires a positive finite step
 * and between one and INPUT_MAX_ACTIONS actions. */
replay_status_t replay_init(replay_t *replay, replay_step_t *storage, size_t capacity,
                            replay_config_t config);

/* Accumulates this frame's pressed actions until the next successful record. */
replay_status_t replay_latch(replay_t *replay, const input_t *input);

/* Appends the axes consumed now, pending presses and the exact applied look angles.
 * A full buffer or a nonfinite value leaves the recording and pending presses unchanged. */
replay_status_t replay_record(replay_t *replay, const input_t *input, replay_look_t look);

/* Loads one tick into the input script and returns its absolute look. Caller applies that
 * look before driving the simulation. An out-of-range index leaves both outputs unchanged. */
replay_status_t replay_apply(const replay_t *replay, input_t *input, replay_look_t *out_look,
                             size_t index);

/* Maps each file slot to a distinct action below INPUT_MAX_ACTIONS. map.count must equal
 * config.actions. Unmapped actions are cleared. Invalid maps leave both outputs unchanged. */
replay_status_t replay_apply_mapped(const replay_t *replay, replay_output_t out,
                                    size_t index, replay_map_t map);

/* Writes a complete versioned little-endian file from an initialized recording. */
replay_status_t replay_save(const replay_t *replay, const char *path);

/* Loads a complete file into initialized storage. Requires matching step and action count.
 * After argument checks, a failed load clears count and pending presses.
 * Scratch records may have changed. */
replay_status_t replay_load(replay_t *replay, const char *path);

/* Loads the same versioned format from exactly size bytes, without file I/O or allocation.
 * The source must not overlap replay storage. NULL with zero size is a truncated header.
 * Header, capacity, trailing-byte and failure rules match replay_load. */
replay_status_t replay_load_buffer(replay_t *replay, const uint8_t *bytes, size_t size);

/* FNV-1a 64 of live body poses, velocities and ground flags, then live node local transforms
 * in slot order. A body pose uses the TRS position and rotation or the full manual matrix.
 * Skips vacant slots and interpolation history. Frame-driven nodes, such
 * as a chase camera, make this hash depend on frame timing. A stale body returns
 * REPLAY_ERR_SCENE. Errors leave the output unchanged. */
replay_status_t replay_hash(const physics_world_t *world, uint64_t *out_hash);

/* Hashes the same live body fields, then only the specified node transforms, in slot order.
 * Pass the simulation nodes, including any ancestors whose transforms affect gameplay.
 * Duplicate references are hashed once. NULL with zero count selects no node transforms.
 * At most SCENE_MAX_NODES references are accepted. Stale references return REPLAY_ERR_SCENE.
 * Errors leave the output unchanged. */
replay_status_t replay_hash_nodes(const physics_world_t *world, uint64_t *out_hash,
                                  const nn_ref_t *nodes, size_t count);

/* Extend a gameplay hash with one game-owned binary32 field, little-endian.
 * Use a stable field order instead of hashing a struct with padding. */
uint64_t replay_hash_float(uint64_t hash, float value);

#endif /* NN_REPLAY_H */
