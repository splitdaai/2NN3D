#ifndef NN_ANIMATION_H
#define NN_ANIMATION_H

#include <stddef.h>
#include <stdint.h>

#include "nn3d/ease.h"
#include "nn3d/id.h"
#include "nn3d/quat.h"

enum { ANIM_INFLUENCES = 4 };

typedef enum {
    ANIM_OK = 0,
    ANIM_ERR_ARG = -1,
    ANIM_ERR_LIMIT = -2
} anim_status_t;

typedef enum {
    ANIM_TRANSLATION,
    ANIM_ROTATION,
    ANIM_SCALE
} anim_path_t;

typedef enum {
    ANIM_STEP,
    ANIM_LINEAR
} anim_interpolation_t;

typedef struct {
    vec3_t position;
    quat_t rotation;
    vec3_t scale;
} anim_local_t;

typedef struct {
    size_t parent; /* NN_NONE or an earlier joint. */
    anim_local_t rest;
    mat4_t inverse_bind;
} anim_joint_t;

typedef struct {
    const anim_joint_t *joints;
    size_t count;
} anim_skeleton_t;

typedef union {
    vec3_t vector;
    quat_t rotation;
} anim_value_t;

typedef struct {
    size_t joint;
    anim_path_t path;
    anim_interpolation_t interpolation;
    const float *times_s;
    const anim_value_t *values;
    size_t count;
} anim_channel_t;

/* Borrowed immutable arrays. Keep joints, channels and key data alive and unchanged
 * until the last sample. Duration is the final key time. */
typedef struct {
    anim_skeleton_t skeleton;
    const anim_channel_t *channels;
    size_t count;
    float duration_s;
} anim_clip_t;

/* Caller-owned pose and matrix spans, in skeleton order. */
typedef struct {
    anim_local_t *items;
    size_t count;
} anim_pose_t;

typedef struct {
    mat4_t *model;
    mat4_t *skin;
    size_t capacity;
} anim_palette_t;

/* One pose of scratch space in local and model, plus the complete skin output.
 * Supply three separate arrays. Capacities count joints and matrices, not bytes. */
typedef struct {
    anim_local_t *local;
    mat4_t *model;
    size_t joint_capacity;
    mat4_t *skin;
    size_t matrix_capacity;
} anim_bake_t;

typedef struct {
    const anim_clip_t *clip;
    double time_s;
    bool loop;
} anim_player_t;

typedef struct {
    float duration_s;
    ease_kind_t curve;
} anim_fade_t;

typedef struct {
    vec3_t translation; /* Delta in the clip's XZ plane. */
    float yaw_rad;
} anim_motion_t;

typedef struct {
    const anim_local_t *source;
    size_t count;
    float duration_s;
    double elapsed_s; /* Accumulate fixed steps without rounding to float every tick. */
    ease_kind_t curve;
    float weight;
} anim_transition_t;

typedef struct {
    uint16_t joints[ANIM_INFLUENCES];
    float weights[ANIM_INFLUENCES];
} anim_weights_t;

/* Validates parent order, finite transforms and unit rotations. No allocations. */
anim_status_t anim_skeleton_init(anim_skeleton_t *out, const anim_joint_t *joints, size_t count);

/* Validates channel targets and strictly increasing key times starting at or after zero.
 * Each (joint, path) may occur once. Requires an initialized skeleton. */
anim_status_t anim_clip_init(anim_clip_t *out, anim_skeleton_t skeleton,
                             const anim_channel_t *channels, size_t count);

/* Sample an initialized clip into one local transform per joint. Missing channels
 * use rest components. Negative times wrap for looping playback or clamp to zero. */
anim_status_t anim_sample(const anim_clip_t *clip, anim_pose_t out, double time_s, bool loop);

/* Advance once per fixed simulation step with nonnegative dt. Initialize player->time_s
 * to zero. Accumulated times within double roundoff of float keys snap to the key.
 * With motion, extract joint zero's planar displacement and yaw even across wraps,
 * restoring its rest XZ and yaw while retaining height, pitch and roll. */
anim_status_t anim_step(anim_player_t *player, anim_pose_t out, anim_motion_t *motion,
                        double dt_s);

/* Interpolate poses on the shortest arc. Use previous and current fixed poses with
 * the frame alpha for rendering. Either input may also be the output. */
anim_status_t anim_blend(anim_pose_t out, const anim_local_t *a, const anim_local_t *b,
                         float weight);

/* Interrupt at any time by passing the current displayed pose. Holds that pose in
 * caller-provided storage until the next transition. Duration zero switches immediately. */
anim_status_t anim_transition_begin(anim_transition_t *fade, anim_pose_t storage,
                                    const anim_local_t *displayed, anim_fade_t settings);

/* Advance towards a live destination pose. fade->weight tracks the incoming share.
 * Keep the output separate from the source snapshot. */
anim_status_t anim_transition_step(anim_transition_t *fade, anim_local_t *out,
                                   const anim_local_t *target, float dt_s);

/* One parent-first pass writes model matrices and model * inverse_bind skin matrices.
 * Supply distinct arrays with capacity for at least skeleton.count joints. */
anim_status_t anim_build_palette(anim_skeleton_t skeleton, anim_palette_t out,
                                 const anim_local_t *pose);

/* Bake an initialized, positive-duration clip into frame-major skin matrices.
 * Sample evenly from zero, excluding the repeated endpoint. Each sample stores
 * skeleton.count matrices in joint order, including the root's motion. */
anim_status_t anim_bake_loop(const anim_clip_t *clip, size_t samples, anim_bake_t out);

/* Import helper. Rejects out-of-range indices, negative or nonfinite weights, and
 * zero totals. Normalizes all four weights atomically. */
anim_status_t anim_normalize_weights(anim_weights_t *vertex, size_t joint_count);

/* Conservative origin-centred bound for the current palette, including scale and shear. */
float anim_compute_radius(float radius_m, const mat4_t *skin, size_t count);

#endif /* NN_ANIMATION_H */
