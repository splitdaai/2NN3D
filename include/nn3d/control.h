#ifndef NN_CONTROL_H
#define NN_CONTROL_H

#include <stdbool.h>
#include <stddef.h>

#include "nn3d/input.h"
#include "nn3d/physics.h"

typedef enum {
    CONTROL_OK = 0,
    CONTROL_ERR_ARG = -1,
    CONTROL_ERR_SCENE = -2,
    CONTROL_ERR_PHYSICS = -3
} control_status_t;

typedef enum {
    CONTROL_DRIVE_PHYSICS = 0,
    CONTROL_DRIVE_KINEMATIC = 1
} control_drive_t;

/* The game's action ids for each thing the controller reads. */
typedef struct {
    size_t forward;
    size_t strafe;
    size_t rise;
    size_t look_x;
    size_t look_y;
    size_t jump;
} control_actions_t;

/* How strongly input moves the node. Look rates are radians per pixel. */
typedef struct {
    float accel_mps2;
    float jump_mps;
    float fly_mps;
    float yaw_per_px;
    float pitch_per_px;
    float pitch_limit_rad;

    /* A positive max enables target speed. Start with 6 m/s, accel_mps2 = 24,
     * friction = 6/s, stop speed = 2 m/s. Air max zero uses the ground max.
     * Try air accel = 5 m/s^2 and zero air friction for a responsive jump.
     * The body's horizontal cap, if any, remains an independent hard limit. */
    float max_speed_mps;
    float friction;
    float stop_speed_mps;
    float air_max_speed_mps;
    float air_accel_mps2;
    float air_friction;
    float air_stop_speed_mps;
    /* Radians from horizontal. Try 0.8, 0.12 m snap and 0.25 m step height.
     * Zero leaves each feature off. */
    float slope_limit_rad;
    float snap_m;
    float step_height_m;

    /* At 60 Hz try 5 steps of grace, 6 steps of buffering and jump_cut = 0.5.
     * Bind jump as both a press and a positive held axis for cut and apex hang.
     * Script that axis with input_script_axis. Both signals are replayed. */
    size_t coyote_steps;
    size_t jump_buffer_steps;
    float jump_cut;
    /* Zero uses normal gravity. Try rise 1, fall 2, apex 0.5 within 1 m/s. */
    float rise_gravity;
    float fall_gravity;
    float apex_gravity;
    float apex_speed_mps;
} control_tuning_t;

typedef struct {
    size_t remaining;
} control_buffer_t;

/* scene, physics, and input are borrowed and outlive the controller. */
typedef struct {
    scene_t *scene;
    physics_world_t *physics;
    input_t *input;
    control_actions_t actions;
    control_tuning_t tuning;
} control_cfg_t;

/* body.slot is NN_NONE in kinematic mode. Physics mode drives a root body.
 * Kinematic mode writes the node directly. jump_latched holds a jump press
 * until the next simulation step consumes it. */
typedef struct {
    control_cfg_t cfg;
    nn_ref_t node;
    nn_ref_t body;
    control_drive_t drive;
    bool jump_latched;
    control_buffer_t jump_buffer;
    size_t coyote_left;
    bool rising;
} control_t;

/* Set pending for the press and up to 'steps' subsequent calls. Clear remaining
 * when consumed. Returns CONTROL_ERR_ARG on NULL without changing the buffer or output. */
control_status_t control_buffer_step(control_buffer_t *buffer, bool *pending, bool pressed,
                                     size_t steps);

/* Planar wish direction. +forward moves along planar_forward.
 * +strafe moves along planar_forward × up. Length is at most 1. */
vec3_t control_wish_dir(vec3_t planar_forward, float forward, float strafe);

/* Free-camera wish direction. Rise is world up, not camera up. */
vec3_t control_fly_dir(vec3_t forward, float forward_axis, float strafe, float rise);

/* Stores the configuration. Starts unattached.
 * Fails with CONTROL_ERR_ARG on NULL or a NULL borrowed pointer. */
control_status_t control_init(control_t *control, control_cfg_t cfg);

/* Binds the controller to a node. Physics mode also binds a body.
 * Drops any latched jump. Fails with CONTROL_ERR_ARG on NULL, a missing
 * node, or physics mode without a body. */
control_status_t control_attach(control_t *control, size_t node, size_t body,
                                control_drive_t drive);

/* Applies mouse look to the bound node. Call once per frame, before
 * scene_update. Fails with CONTROL_ERR_ARG when unattached and
 * CONTROL_ERR_SCENE when the node is gone. */
control_status_t control_look(control_t *control);

/* Applies the same mouse look as control_look. When it changes the pose, writes the exact
 * Euler angles sent to the scene. When there is no look delta or on error, preserves the
 * caller's angles. Initialize them to the node's authored pose and update them on resets.
 * Pass NULL to omit capture, as control_look does. */
control_status_t control_look_capture(control_t *control, vec3_t *inout_euler_rad);

/* Latches this frame's jump press for the next simulation step, so a
 * frame that runs no step cannot lose it. Call once per frame.
 * Fails with CONTROL_ERR_ARG on NULL. */
control_status_t control_latch(control_t *control);

/* Applies movement for one simulation step of dt_s seconds. Call after
 * scene_update so the forward matches the look. Consumes a latched jump.
 * Fails with CONTROL_ERR_ARG when unattached or dt_s is negative,
 * CONTROL_ERR_SCENE or CONTROL_ERR_PHYSICS when the target is gone. */
control_status_t control_drive(control_t *control, float dt_s);

#endif /* NN_CONTROL_H */
