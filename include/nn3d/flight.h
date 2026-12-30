#ifndef NN_FLIGHT_H
#define NN_FLIGHT_H

#include <stdbool.h>
#include <stddef.h>

#include "nn3d/input.h"
#include "nn3d/physics.h"
#include "nn3d/quat.h"

typedef enum {
    FLIGHT_OK = 0,
    FLIGHT_ERR_ARG = -1
} flight_status_t;

/* The game's action ids. Positive turn is left, tilt raises the nose, lift climbs and
 * throttle drives forward. Negative throttle slows, then reverses. Brake ranges from 0 to 1
 * and boost is any positive value or an edge. Look follows the mouse, right and down
 * positive. */
typedef struct {
    size_t turn;
    size_t tilt;
    size_t lift;
    size_t throttle;
    size_t brake;
    size_t boost;
    size_t look_x;
    size_t look_y;
} flight_actions_t;

/* Rates and limits at full input. Every value is finite and not negative. Zero disables
 * that part of the motion. pitch_limit_rad must be below a right angle. */
typedef struct {
    float yaw_rad_s;
    float pitch_rad_s;
    float pitch_limit_rad;
    float look_yaw_per_px;
    float look_pitch_per_px;
    float look_yaw_rad_s; /* Analog look at full stick. */
    float look_pitch_rad_s;
    float bank_rad;       /* Roll into a full turn. */
    float bank_s;         /* Half-life of the roll. Zero follows immediately. */
    float look_bank_rad_s; /* Look rate that banks fully. Zero looks without banking. */
    float lift_mps;
    float lift_mps2;
    float cruise_mps;
    float boost_mps;
    float reverse_mps;
    float drive_mps2;
    float boost_mps2;
    float brake_mps2;     /* Also slows forward flight on negative throttle. */
    float reverse_mps2;
    float coast_mps2;     /* Constant and speed-proportional slowing without throttle. */
    float coast_per_s;
} flight_tuning_t;

/* One frame of input. Turn, tilt, lift and throttle range from -1 to 1 and brake from
 * 0 to 1. The look angles are this frame's whole change, positive left and up.
 * Set frame_s to bank at the corresponding rate. Zero treats the look as a single step. */
typedef struct {
    float turn;
    float tilt;
    float lift;
    float throttle;
    float brake;
    bool boost;            /* Held for every step. */
    float look_yaw_rad;
    float look_pitch_rad;
    float frame_s;
    bool boost_pressed;    /* An edge for the next step only. */
} flight_command_t;

/* Motion uses the engine's yaw and pitch. Positive roll banks into a left turn. */
typedef struct {
    physics_kinematic_t motion;
    float roll_rad;
} flight_state_t;

/* Set bounded to keep the craft inside volume, where it rebounds as physics_rebound does. */
typedef struct {
    flight_actions_t actions;
    flight_tuning_t tuning;
    flight_state_t start;
    bool bounded;
    physics_volume_t volume;
} flight_cfg_t;

/* The straight line covered by one step. Each step starts where the previous one ended. */
typedef struct {
    vec3_t from;
    vec3_t to;
} flight_path_t;

/* Holds no pointers, so a copy is a complete checkpoint. Read-only after init. */
typedef struct {
    flight_cfg_t cfg;
    flight_state_t state;
    flight_command_t command; /* Input for the next step. */
    flight_command_t held;    /* The latest frame's input without its angles or edge. */
    double look_yaw_rad_s;    /* Bank from the look rate through all steps of the frame. */
    bool pending;             /* A frame has arrived since the last step. */
} flight_t;

/* Display history for a fixed step. Zero on launch or after a snap. */
typedef struct {
    quat_t start;
    bool active;
} flight_look_t;

/* Copy the configuration and take the starting pose. NULL, an action id out of range,
 * invalid tuning, or a start that is nonfinite, over the pitch limit or outside the volume
 * returns ERR_ARG without changing the controller. */
flight_status_t flight_init(flight_t *flight, const flight_cfg_t *cfg);

/* Return to the starting pose and drop any waiting input. NULL is harmless. */
void flight_reset(flight_t *flight);

/* Drop waiting and held controls without disturbing the simulated pose or speeds.
 * Use after a lost input stream. NULL is harmless. */
void flight_cancel_input(flight_t *flight);

/* Add only unconsumed mouse or stick look to a displayed pitch/yaw/roll. Does not
 * advance simulation. Returns false and leaves the angles alone on NULL or no look. */
bool flight_preview_look(const flight_t *flight, vec3_t *angles);

/* Capture the orientation with waiting look applied just before a positive flight_step.
 * Replace the snapshot on every step. NULL or no look gives an inactive snapshot. */
flight_look_t flight_snapshot_look(const flight_t *flight);

/* Adjust interpolated pitch/yaw/roll for the last step's snapshot and any new look.
 * Use the same alpha as the scene. Returns false and leaves the angles alone on NULL,
 * alpha outside [0, 1] or no adjustment. Does not change the controller. */
bool flight_present_look(const flight_t *flight, vec3_t *angles, flight_look_t look, float alpha);

/* Read this frame's mapped actions. frame_s scales analog look and may be zero. A game can
 * change the result before latching it, for example to look only with a button held. NULL or
 * an invalid duration gives an idle command. */
flight_command_t flight_read(const flight_t *flight, const input_t *input, float frame_s);

/* Hand over one frame of input. Call once per frame before its steps. A tap survives frames
 * without a step, and their look angles and durations add up. The first step applies the
 * whole look. NULL, an invalid command or overflow returns ERR_ARG without a change. */
flight_status_t flight_latch(flight_t *flight, const flight_command_t *command);

/* Advance by the game's fixed step and optionally report the travelled line for course
 * checks. Brakes take priority over throttle, and negative throttle over boost. Zero time
 * keeps the pose and waiting input. NULL, invalid time or motion beyond the range of a
 * float returns ERR_ARG without a change. */
flight_status_t flight_step(flight_t *flight, flight_path_t *out_path, float dt_s);

/* The orientation for a craft whose model faces -Z. */
quat_t flight_rotation(const flight_state_t *state);

/* World velocity from forward and vertical speed. */
vec3_t flight_velocity(const flight_state_t *state);

#endif /* NN_FLIGHT_H */
