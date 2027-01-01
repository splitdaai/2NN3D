/* Wheeled motion on a dynamic root. The caller advances physics after control_drive. */

#include <assert.h>
#include <math.h>

#include "control_internal.h"

static const float VEHICLE_HALF_PI = 1.570796327f;

/* Check that the action IDs and all rates are usable before changing the binding. */
static bool vehicle_valid_config(const control_vehicle_cfg_t *cfg);

/* Require signed throttle and steering, plus a nonnegative brake, all at most unit size. */
static bool vehicle_is_command(control_vehicle_command_t command);

/* Require finite velocities, heading and travel with nonsingular steering. */
static bool vehicle_is_motion(const control_vehicle_motion_t *motion);

/* Keep the last nonzero sample of each channel until a step consumes it. */
static control_vehicle_command_t vehicle_pending(control_vehicle_command_t previous,
                                                  control_vehicle_command_t current);

/* Clear taps after one positive step and retain the latest held axes. */
static void vehicle_consume(control_vehicle_state_t *state);

/* Braking and coasting can stop the vehicle but cannot put it in reverse. */
static float vehicle_speed(const control_vehicle_cfg_t *cfg, control_vehicle_command_t command,
                           float speed, float dt_s);

/* Advance the rack towards the target without exceeding its slew rate. */
static float vehicle_steer(const control_vehicle_cfg_t *cfg, float steer_rad, float target,
                           float dt_s);

control_status_t control_vehicle_bind(control_t *control, control_vehicle_cfg_t cfg)
{
    if (!control_has_dynamic_root(control) || !control->cfg.input || !vehicle_valid_config(&cfg))
        return CONTROL_ERR_ARG;
    control->vehicle_cfg = cfg;
    control->vehicle_enabled = true;
    control->vehicle = (control_vehicle_state_t){0};
    return CONTROL_OK;
}

control_status_t control_vehicle_take(control_t *control, control_vehicle_command_t *out)
{
    if (!control || !out || !control->vehicle_enabled)
        return CONTROL_ERR_ARG;
    *out = control->vehicle.command;
    vehicle_consume(&control->vehicle);
    return CONTROL_OK;
}

control_status_t control_vehicle_advance(control_vehicle_motion_t *motion,
                                         const control_vehicle_cfg_t *cfg,
                                         control_vehicle_command_t command, float dt_s)
{
    if (!motion || !cfg || !vehicle_valid_config(cfg) || !vehicle_is_motion(motion) ||
        !vehicle_is_command(command) || !isfinite(dt_s) || dt_s < 0)
        return CONTROL_ERR_ARG;
    if (dt_s == 0)
        return CONTROL_OK;

    vec3_t velocity = motion->velocity_mps;
    float speed = -sinf(motion->yaw_rad) * velocity.x - cosf(motion->yaw_rad) * velocity.z;
    speed = vehicle_speed(cfg, command, speed, dt_s);
    float target = cfg->steer_positive_right ? -command.steer : command.steer;
    float steer = vehicle_steer(cfg, motion->steer_rad, target, dt_s);
    float travel = speed * dt_s;
    float yaw = motion->yaw_rad + travel * tanf(steer) / cfg->wheelbase_m;
    float distance = motion->distance_m + travel;
    if (!isfinite(yaw) || !isfinite(distance))
        return CONTROL_ERR_ARG;
    *motion = (control_vehicle_motion_t){
        .velocity_mps = vec_make(-sinf(yaw) * speed, velocity.y, -cosf(yaw) * speed),
        .yaw_rad = yaw, .steer_rad = steer, .distance_m = distance
    };
    return CONTROL_OK;
}

float control_vehicle_moved(vec3_t before, vec3_t after, float yaw_rad)
{
    return (before.x - after.x) * sinf(yaw_rad) + (before.z - after.z) * cosf(yaw_rad);
}

control_status_t control_vehicle_latch(control_t *control)
{
    assert(control && control->vehicle_enabled);
    const input_t *input = control->cfg.input;
    control_vehicle_actions_t actions = control->vehicle_cfg.actions;
    float parking = input_axis(input, actions.parking_brake);
    control_vehicle_command_t held = {
        .throttle = input_axis(input, actions.throttle),
        .brake = input_axis(input, actions.brake),
        .steer = input_axis(input, actions.steer),
        .parking_brake = parking > 0
    };
    if (!vehicle_is_command(held) || !(parking >= 0 && parking <= 1))
        return CONTROL_ERR_ARG;

    control_vehicle_state_t *state = &control->vehicle;
    state->hold_throttle = held.throttle != 0;
    state->hold_brake = held.brake != 0;
    state->hold_steer = held.steer != 0;
    state->hold_parking = held.parking_brake;
    if (input_is_pressed(input, actions.parking_brake))
        held.parking_brake = true;
    state->command = state->pending ? vehicle_pending(state->command, held) : held;
    state->pending = true;
    return CONTROL_OK;
}

control_status_t control_vehicle_step(control_t *control, float dt_s)
{
    assert(control && control->vehicle_enabled && dt_s >= 0);
    if (!control_has_dynamic_root(control))
        return CONTROL_ERR_ARG;
    if (dt_s == 0)
        return CONTROL_OK;
    size_t node = control->node.slot;
    size_t body = control->body.slot;
    physics_world_t *world = control->cfg.physics;
    vec3_t angles = vec_zero();
    if (scene_euler(world->scene, &angles, node) != SCENE_OK)
        return CONTROL_ERR_SCENE;
    control_vehicle_state_t *state = &control->vehicle;
    control_vehicle_motion_t motion = {
        .velocity_mps = world->bodies[body].velocity_mps, .yaw_rad = angles.y,
        .steer_rad = state->steer_rad, .distance_m = state->distance_m
    };
    control_status_t status = control_vehicle_advance(&motion, &control->vehicle_cfg,
                                                       state->command, dt_s);
    if (status != CONTROL_OK)
        return status;
    angles.y = motion.yaw_rad;
    if (scene_set_euler(world->scene, node, angles) != SCENE_OK)
        return CONTROL_ERR_SCENE;
    if (physics_set_velocity(world, body, motion.velocity_mps) != PHYSICS_OK)
        return CONTROL_ERR_PHYSICS;
    world->bodies[body].motion.own_friction = true;
    state->distance_m = motion.distance_m;
    state->steer_rad = motion.steer_rad;
    vehicle_consume(state);
    return CONTROL_OK;
}

static void vehicle_consume(control_vehicle_state_t *state)
{
    assert(state);
    if (!state->hold_throttle)
        state->command.throttle = 0;
    if (!state->hold_brake)
        state->command.brake = 0;
    if (!state->hold_steer)
        state->command.steer = 0;
    state->command.parking_brake = state->hold_parking;
    state->pending = false;
}

static bool vehicle_valid_config(const control_vehicle_cfg_t *cfg)
{
    assert(cfg);
    control_vehicle_actions_t a = cfg->actions;
    return a.throttle < INPUT_MAX_ACTIONS && a.brake < INPUT_MAX_ACTIONS &&
           a.parking_brake < INPUT_MAX_ACTIONS && a.steer < INPUT_MAX_ACTIONS &&
           isfinite(cfg->wheelbase_m) && cfg->wheelbase_m > 0 &&
           isfinite(cfg->accel_mps2) && cfg->accel_mps2 > 0 &&
           isfinite(cfg->brake_mps2) && cfg->brake_mps2 > 0 &&
           isfinite(cfg->parking_brake_mps2) && cfg->parking_brake_mps2 > 0 &&
           isfinite(cfg->drag_mps2) && cfg->drag_mps2 >= 0 &&
           isfinite(cfg->max_speed_mps) && cfg->max_speed_mps > 0 &&
           isfinite(cfg->reverse_mps) && cfg->reverse_mps > 0 &&
           cfg->steer_limit_rad > 0 && cfg->steer_limit_rad < VEHICLE_HALF_PI &&
           isfinite(cfg->steer_rate_rad_s) && cfg->steer_rate_rad_s > 0;
}

static bool vehicle_is_command(control_vehicle_command_t command)
{
    return fabsf(command.throttle) <= 1 && fabsf(command.steer) <= 1 &&
           command.brake >= 0 && command.brake <= 1;
}

static bool vehicle_is_motion(const control_vehicle_motion_t *motion)
{
    assert(motion);
    vec3_t velocity = motion->velocity_mps;
    return isfinite(velocity.x) && isfinite(velocity.y) && isfinite(velocity.z) &&
           isfinite(motion->yaw_rad) && isfinite(motion->distance_m) &&
           fabsf(motion->steer_rad) < VEHICLE_HALF_PI;
}

static control_vehicle_command_t vehicle_pending(control_vehicle_command_t previous,
                                                  control_vehicle_command_t current)
{
    if (current.throttle == 0)
        current.throttle = previous.throttle;
    if (current.brake == 0)
        current.brake = previous.brake;
    if (current.steer == 0)
        current.steer = previous.steer;
    current.parking_brake = current.parking_brake || previous.parking_brake;
    return current;
}

static float vehicle_speed(const control_vehicle_cfg_t *cfg, control_vehicle_command_t command,
                           float speed, float dt_s)
{
    assert(cfg && dt_s > 0);
    if (command.parking_brake || command.brake > 0 || command.throttle == 0) {
        float rate = command.brake > 0 ? command.brake * cfg->brake_mps2 : cfg->drag_mps2;
        if (command.parking_brake)
            rate = fmaxf(rate, cfg->parking_brake_mps2);
        speed = copysignf(fmaxf(0, fabsf(speed) - rate * dt_s), speed);
    } else {
        speed += command.throttle * cfg->accel_mps2 * dt_s;
    }
    return vec_clampf(speed, -cfg->reverse_mps, cfg->max_speed_mps);
}

static float vehicle_steer(const control_vehicle_cfg_t *cfg, float steer_rad, float target,
                           float dt_s)
{
    assert(cfg && dt_s > 0);
    float limit = cfg->steer_rate_rad_s * dt_s;
    float delta = target * cfg->steer_limit_rad - steer_rad;
    return steer_rad + vec_clampf(delta, -limit, limit);
}
