#ifndef NN_TIMESTEP_H
#define NN_TIMESTEP_H

#include <stddef.h>

typedef enum {
    TIMESTEP_OK = 0,
    TIMESTEP_ERR_ARG = -1
} timestep_status_t;

/* step_s is the fixed simulation step. max_frame_s clamps one long frame.
 * max_steps caps the steps a single frame may run. */
typedef struct {
    float step_s;
    float max_frame_s;
    size_t max_steps;
} timestep_cfg_t;

/* accumulator_s is frame time not yet simulated. It is below cfg.step_s
 * after every timestep_advance. */
typedef struct {
    timestep_cfg_t cfg;
    float accumulator_s;
    size_t held_steps;
} timestep_t;

/* Stores the configuration with an empty accumulator.
 * Fails with TIMESTEP_ERR_ARG on NULL, a non-positive or nonfinite step or frame clamp,
 * or zero max_steps. */
timestep_status_t timestep_init(timestep_t *timestep, timestep_cfg_t cfg);

/* Replace the hold with min(steps, cap) fixed intervals. Zero cancels it.
 * Held steps consume time and the usual frame budget without running simulation.
 * A frame crossing the end of the hold returns only its remaining steps.
 * Fractional time still drives interpolation. Snapshot the current pose again
 * to hold it on screen. Input latching belongs to the caller. */
timestep_status_t timestep_hold(timestep_t *timestep, size_t steps, size_t cap);

/* Adds one frame's time and writes how many fixed steps to run now.
 * A negative frame counts as zero. Backlog beyond max_steps is dropped so
 * a slow frame cannot snowball. A frame may yield zero steps.
 * A NULL pointer or nonfinite frame returns TIMESTEP_ERR_ARG without
 * changing the accumulator or the caller's step count. */
timestep_status_t timestep_advance(timestep_t *timestep, size_t *out_steps, float frame_s);

/* Fraction of the interval from the previous to the latest fixed pose.
 * Returns zero for a missing or uninitialized clock. */
float timestep_alpha(const timestep_t *timestep);

#endif /* NN_TIMESTEP_H */
