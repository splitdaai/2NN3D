/* flight.c: arcade flight on the game's fixed step, in the engine's axes. */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#include "nn3d/ease.h"
#include "nn3d/flight.h"

static const float FLIGHT_TURN_RAD = 6.28318530718f;
static const float FLIGHT_RIGHT_RAD = 1.57079632679f;

/* Check that every action names a slot in the input map. */
static bool flight_is_mapped(const flight_actions_t *actions);

/* Check a list of settings that must be finite and not negative. */
static bool flight_is_scale(const float *values, size_t count);

/* Check every rate, limit and response. */
static bool flight_is_tuning(const flight_tuning_t *tuning);

/* Check a starting pose against the pitch limit and the optional volume. */
static bool flight_is_start(const flight_cfg_t *cfg);

/* True within [-1, 1]. False for NaN. */
static bool flight_is_axis(float value);

/* Keep a waiting tap when the later frame has released it. */
static float flight_keep(float waiting, float latest);

/* Merge a later frame into input that no step has used yet. */
static flight_command_t flight_merge(flight_command_t waiting, flight_command_t latest);

/* Turn, pitch and bank for one step, including the whole waiting look. */
static void flight_steer(flight_state_t *state, const flight_t *flight, float dt_s);

/* Forward speed after one step of throttle, brake or coasting. */
static float flight_speed(const flight_tuning_t *tuning, const flight_command_t *command,
                          float speed_mps, float dt_s);

/* Slow forward flight to a stop, then spend the rest of the step reversing. */
static float flight_reverse(const flight_tuning_t *tuning, float throttle, float speed_mps,
                            float dt_s);

/* Move toward goal by at most limit. */
static float flight_approach(float value, float goal, float limit);

flight_status_t flight_init(flight_t *flight, const flight_cfg_t *cfg)
{
    if (!flight || !cfg || !flight_is_mapped(&cfg->actions) || !flight_is_tuning(&cfg->tuning) ||
        !flight_is_start(cfg))
        return FLIGHT_ERR_ARG;
    *flight = (flight_t){.cfg = *cfg, .state = cfg->start};
    return FLIGHT_OK;
}

void flight_reset(flight_t *flight)
{
    if (flight)
        *flight = (flight_t){.cfg = flight->cfg, .state = flight->cfg.start};
}

void flight_cancel_input(flight_t *flight)
{
    if (flight)
        *flight = (flight_t){.cfg = flight->cfg, .state = flight->state};
}

bool flight_preview_look(const flight_t *flight, vec3_t *angles)
{
    if (!flight || !angles || !flight->pending)
        return false;
    const flight_command_t *look = &flight->command;
    if (look->look_yaw_rad == 0 && look->look_pitch_rad == 0)
        return false;
    float limit = flight->cfg.tuning.pitch_limit_rad;
    angles->x = vec_clampf(angles->x + look->look_pitch_rad, -limit, limit);
    angles->y = remainderf(angles->y + look->look_yaw_rad, FLIGHT_TURN_RAD);
    return true;
}

flight_look_t flight_snapshot_look(const flight_t *flight)
{
    if (!flight)
        return (flight_look_t){0};
    const physics_kinematic_t *motion = &flight->state.motion;
    vec3_t angles = {motion->pitch_rad, motion->yaw_rad, flight->state.roll_rad};
    if (!flight_preview_look(flight, &angles))
        return (flight_look_t){0};
    return (flight_look_t){.start = quat_from_euler(angles), .active = true};
}

bool flight_present_look(const flight_t *flight, vec3_t *angles, flight_look_t look, float alpha)
{
    if (!flight || !angles || !(alpha >= 0 && alpha <= 1))
        return false;
    /* Start at the previewed look so the consuming step cannot pull the view back.
     * Continue interpolating the turn and bank, then apply any newer input. */
    if (look.active)
        *angles = quat_euler(quat_nlerp(look.start, flight_rotation(&flight->state), alpha));
    return flight_preview_look(flight, angles) || look.active;
}

flight_command_t flight_read(const flight_t *flight, const input_t *input, float frame_s)
{
    flight_command_t command = {0};
    if (!flight || !input || !isfinite(frame_s) || frame_s < 0)
        return command;
    const flight_actions_t *actions = &flight->cfg.actions;
    const flight_tuning_t *tuning = &flight->cfg.tuning;
    command.turn = input_axis(input, actions->turn);
    command.tilt = input_axis(input, actions->tilt);
    command.lift = input_axis(input, actions->lift);
    command.throttle = input_axis(input, actions->throttle);
    command.brake = input_axis(input, actions->brake);
    /* A key pressed and released within one frame only leaves an edge. */
    command.boost = input_axis(input, actions->boost) > 0;
    command.boost_pressed = input_is_pressed(input, actions->boost);
    command.frame_s = frame_s;
    /* Devices count right and down. The engine turns left and pitches up. */
    command.look_yaw_rad = -input_look_delta(input, actions->look_x, tuning->look_yaw_per_px,
                                             tuning->look_yaw_rad_s * frame_s);
    command.look_pitch_rad = -input_look_delta(input, actions->look_y, tuning->look_pitch_per_px,
                                               tuning->look_pitch_rad_s * frame_s);
    return command;
}

flight_status_t flight_latch(flight_t *flight, const flight_command_t *command)
{
    if (!flight || !command || !flight_is_axis(command->turn) || !flight_is_axis(command->tilt) ||
        !flight_is_axis(command->lift) || !flight_is_axis(command->throttle) ||
        !flight_is_axis(command->brake) || command->brake < 0 ||
        !(command->frame_s >= 0))
        return FLIGHT_ERR_ARG;
    flight_command_t next = flight->pending ? flight_merge(flight->command, *command) : *command;
    if (!isfinite(next.look_yaw_rad) || !isfinite(next.look_pitch_rad) || !isfinite(next.frame_s))
        return FLIGHT_ERR_ARG;
    /* Use the final angles after the caller's edits, including any frames without a step. */
    flight->look_yaw_rad_s = next.frame_s > 0 ? (double)next.look_yaw_rad / next.frame_s : 0;
    flight->held = *command;
    flight->held.boost_pressed = false;
    flight->held.look_yaw_rad = 0;
    flight->held.look_pitch_rad = 0;
    flight->command = next;
    flight->pending = true;
    return FLIGHT_OK;
}

flight_status_t flight_step(flight_t *flight, flight_path_t *out_path, float dt_s)
{
    if (!flight || !isfinite(dt_s) || dt_s < 0)
        return FLIGHT_ERR_ARG;
    flight_state_t state = flight->state;
    vec3_t from = state.motion.position;
    if (dt_s > 0) {
        const flight_tuning_t *tuning = &flight->cfg.tuning;
        const flight_command_t *command = &flight->command;
        flight_steer(&state, flight, dt_s);
        physics_kinematic_t *motion = &state.motion;
        motion->speed_mps = flight_speed(tuning, command, motion->speed_mps, dt_s);
        motion->vertical_mps = flight_approach(motion->vertical_mps,
                                               command->lift * tuning->lift_mps,
                                               tuning->lift_mps2 * dt_s);
        motion->position = vec_add(from, vec_scale(flight_velocity(&state), dt_s));
        if (flight->cfg.bounded && physics_rebound(motion, &flight->cfg.volume) != PHYSICS_OK)
            return FLIGHT_ERR_ARG;
        if (!isfinite(motion->position.x) || !isfinite(motion->position.y) ||
            !isfinite(motion->position.z) || !isfinite(motion->yaw_rad) ||
            !isfinite(state.roll_rad))
            return FLIGHT_ERR_ARG;
        motion->yaw_rad = remainderf(motion->yaw_rad, FLIGHT_TURN_RAD);
        flight->state = state;
        flight->command = flight->held;
        flight->pending = false;
    }
    if (out_path)
        *out_path = (flight_path_t){.from = from, .to = state.motion.position};
    return FLIGHT_OK;
}

quat_t flight_rotation(const flight_state_t *state)
{
    assert(state);
    return quat_from_euler(vec_make(state->motion.pitch_rad, state->motion.yaw_rad,
                                    state->roll_rad));
}

vec3_t flight_velocity(const flight_state_t *state)
{
    assert(state);
    const physics_kinematic_t *motion = &state->motion;
    float level_mps = motion->speed_mps * cosf(motion->pitch_rad);
    return vec_make(-sinf(motion->yaw_rad) * level_mps,
                    motion->speed_mps * sinf(motion->pitch_rad) + motion->vertical_mps,
                    -cosf(motion->yaw_rad) * level_mps);
}

static bool flight_is_mapped(const flight_actions_t *actions)
{
    assert(actions);
    return actions->turn < INPUT_MAX_ACTIONS && actions->tilt < INPUT_MAX_ACTIONS &&
           actions->lift < INPUT_MAX_ACTIONS && actions->throttle < INPUT_MAX_ACTIONS &&
           actions->brake < INPUT_MAX_ACTIONS && actions->boost < INPUT_MAX_ACTIONS &&
           actions->look_x < INPUT_MAX_ACTIONS && actions->look_y < INPUT_MAX_ACTIONS;
}

static bool flight_is_scale(const float *values, size_t count)
{
    assert(values);
    for (size_t i = 0; i < count; i++) {
        if (!isfinite(values[i]) || values[i] < 0)
            return false;
    }
    return true;
}

static bool flight_is_tuning(const flight_tuning_t *tuning)
{
    assert(tuning);
    const float values[] = {
        tuning->yaw_rad_s, tuning->pitch_rad_s, tuning->pitch_limit_rad,
        tuning->look_yaw_per_px, tuning->look_pitch_per_px, tuning->look_yaw_rad_s,
        tuning->look_pitch_rad_s, tuning->bank_rad, tuning->bank_s, tuning->look_bank_rad_s,
        tuning->lift_mps, tuning->lift_mps2, tuning->cruise_mps, tuning->boost_mps,
        tuning->reverse_mps, tuning->drive_mps2, tuning->boost_mps2, tuning->brake_mps2,
        tuning->reverse_mps2, tuning->coast_mps2, tuning->coast_per_s
    };
    return flight_is_scale(values, sizeof(values) / sizeof(values[0])) &&
           tuning->pitch_limit_rad < FLIGHT_RIGHT_RAD;
}

static bool flight_is_start(const flight_cfg_t *cfg)
{
    assert(cfg);
    physics_kinematic_t motion = cfg->start.motion;
    vec3_t position = motion.position;
    if (!isfinite(position.x) || !isfinite(position.y) || !isfinite(position.z) ||
        !isfinite(motion.yaw_rad) || !isfinite(motion.speed_mps) ||
        !isfinite(motion.vertical_mps) || !isfinite(cfg->start.roll_rad) ||
        !(fabsf(motion.pitch_rad) <= cfg->tuning.pitch_limit_rad))
        return false;
    if (!cfg->bounded)
        return true;
    /* A start inside the volume comes back unmoved. */
    return physics_rebound(&motion, &cfg->volume) == PHYSICS_OK &&
           vec_near(motion.position, position, 0);
}

static bool flight_is_axis(float value)
{
    return fabsf(value) <= 1;
}

static float flight_keep(float waiting, float latest)
{
    return latest != 0 ? latest : waiting;
}

static flight_command_t flight_merge(flight_command_t waiting, flight_command_t latest)
{
    return (flight_command_t){
        .turn = flight_keep(waiting.turn, latest.turn),
        .tilt = flight_keep(waiting.tilt, latest.tilt),
        .lift = flight_keep(waiting.lift, latest.lift),
        .throttle = flight_keep(waiting.throttle, latest.throttle),
        .brake = flight_keep(waiting.brake, latest.brake),
        .boost = waiting.boost || latest.boost,
        .boost_pressed = waiting.boost_pressed || latest.boost_pressed,
        .frame_s = waiting.frame_s + latest.frame_s,
        .look_yaw_rad = waiting.look_yaw_rad + latest.look_yaw_rad,
        .look_pitch_rad = waiting.look_pitch_rad + latest.look_pitch_rad
    };
}

static void flight_steer(flight_state_t *state, const flight_t *flight, float dt_s)
{
    assert(state && flight && dt_s > 0);
    const flight_tuning_t *tuning = &flight->cfg.tuning;
    const flight_command_t *command = &flight->command;
    physics_kinematic_t *motion = &state->motion;
    motion->yaw_rad += command->turn * tuning->yaw_rad_s * dt_s + command->look_yaw_rad;
    float pitch = motion->pitch_rad + command->tilt * tuning->pitch_rad_s * dt_s +
                  command->look_pitch_rad;
    motion->pitch_rad = vec_clampf(pitch, -tuning->pitch_limit_rad, tuning->pitch_limit_rad);
    double turn = command->turn;
    if (tuning->look_bank_rad_s > 0) {
        double rate = command->frame_s > 0 ? flight->look_yaw_rad_s :
                      (double)command->look_yaw_rad / dt_s;
        turn += rate / tuning->look_bank_rad_s;
    }
    float bank = tuning->bank_rad * (float)fmin(1, fmax(-1, turn));
    state->roll_rad = ease_damp(state->roll_rad, bank, tuning->bank_s, dt_s);
}

static float flight_speed(const flight_tuning_t *tuning, const flight_command_t *command,
                          float speed_mps, float dt_s)
{
    assert(tuning && command && dt_s > 0);
    if (command->brake > 0)
        return flight_approach(speed_mps, 0, command->brake * tuning->brake_mps2 * dt_s);
    if (command->throttle < 0)
        return flight_reverse(tuning, command->throttle, speed_mps, dt_s);
    if (command->boost || command->boost_pressed)
        return flight_approach(speed_mps, tuning->boost_mps, tuning->boost_mps2 * dt_s);
    if (command->throttle > 0)
        return flight_approach(speed_mps, command->throttle * tuning->cruise_mps,
                               tuning->drive_mps2 * dt_s);
    float drag_mps2 = tuning->coast_mps2 + tuning->coast_per_s * fabsf(speed_mps);
    return flight_approach(speed_mps, 0, drag_mps2 * dt_s);
}

static float flight_reverse(const flight_tuning_t *tuning, float throttle, float speed_mps,
                            float dt_s)
{
    assert(tuning && throttle < 0 && dt_s > 0);
    if (speed_mps > 0) {
        float slowed_mps = speed_mps - tuning->brake_mps2 * dt_s;
        if (slowed_mps >= 0)
            return slowed_mps;
        /* Braking stopped partway through, so its rate is positive here. */
        dt_s -= speed_mps / tuning->brake_mps2;
        speed_mps = 0;
    }
    return flight_approach(speed_mps, throttle * tuning->reverse_mps,
                           tuning->reverse_mps2 * dt_s);
}

static float flight_approach(float value, float goal, float limit)
{
    return value + vec_clampf(goal - value, -limit, limit);
}
