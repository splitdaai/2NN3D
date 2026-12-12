#ifndef NN_EASE_H
#define NN_EASE_H

#include "nn3d/vec.h"

typedef enum {
    EASE_LINEAR = 0,
    EASE_QUAD_IN,
    EASE_QUAD_OUT,
    EASE_QUAD_IN_OUT,
    EASE_CUBIC_IN,
    EASE_CUBIC_OUT,
    EASE_CUBIC_IN_OUT,
    EASE_SMOOTHSTEP,
    EASE_BACK_OUT,
    EASE_ELASTIC_OUT,
    EASE_BOUNCE_OUT,
    EASE_COUNT
} ease_kind_t;

/* Keep the returned state between calls. Velocity is in units per second. */
typedef struct {
    float value;
    float velocity;
} ease_spring_t;

typedef struct {
    vec3_t value;
    vec3_t velocity;
} ease_spring_vec_t;

/* Clamps t to [0, 1] with exact endpoints. Back and elastic can overshoot.
 * Unknown kinds fall back to linear. */
float ease_eval(ease_kind_t kind, float t);

/* Halves the distance to a fixed target every half_life_s seconds.
 * A nonpositive half-life snaps to the target. Nonpositive dt_s skips any step. */
float ease_damp(float value, float target, float half_life_s, float dt_s);
vec3_t ease_damp_vec(vec3_t value, vec3_t target, float half_life_s, float dt_s);

/* Advance toward a fixed target at the given natural frequency in Hz. A ratio of
 * zero oscillates freely, one is critical, and larger ratios are overdamped.
 * Nonpositive frequency or dt_s, or a negative ratio, leaves the state unchanged. */
ease_spring_t ease_spring(ease_spring_t state, float target, float frequency_hz,
                          float damping_ratio, float dt_s);
ease_spring_vec_t ease_spring_vec(ease_spring_vec_t state, vec3_t target, float frequency_hz,
                                  float damping_ratio, float dt_s);

/* Angles in radians, velocity in radians per second. Each step uses the shorter
 * arc and wraps its result to [-pi, pi]. */
float ease_damp_angle(float value_rad, float target_rad, float half_life_s, float dt_s);
ease_spring_t ease_spring_angle(ease_spring_t state, float target_rad, float frequency_hz,
                                float damping_ratio, float dt_s);

#endif /* NN_EASE_H */
