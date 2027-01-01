/* Fixed-step driving on the existing headless sphere fixture. */

#include <math.h>

#include "nn3d/control_replay.h"
#include "nn3d/replay.h"
#include "control_rig.h"
#include "test.h"

enum { GAS, BRAKE, PARK, STEER, VEHICLE_ACTION_COUNT };

static const float VEHICLE_DT_S = 0.25f;
static const control_vehicle_cfg_t VEHICLE_CFG = {
    .actions = {.throttle = GAS, .brake = BRAKE, .parking_brake = PARK, .steer = STEER},
    .wheelbase_m = 2,
    .accel_mps2 = 8,
    .brake_mps2 = 12,
    .parking_brake_mps2 = 16,
    .drag_mps2 = 2,
    .max_speed_mps = 5,
    .reverse_mps = 3,
    .steer_limit_rad = 0.4f,
    .steer_rate_rad_s = 1
};

static const control_vehicle_command_t VEHICLE_STREAM[] = {
    {.throttle = 1}, {.throttle = 1, .steer = 1}, {.steer = 1},
    {.brake = 0.5f}, {.parking_brake = true}, {.throttle = -1, .steer = -1}
};

enum { VEHICLE_TICKS = sizeof(VEHICLE_STREAM) / sizeof(VEHICLE_STREAM[0]) };

/* Keep the large scene and world off the WebAssembly stack. */
static control_rig_t test_vehicle_fixture;

/* Feed the same four action IDs used by playback. */
static void vehicle_input(input_t *input, control_vehicle_command_t command);
/* Check one or more steps on a single sampled frame. */
static bool vehicle_drive(control_rig_t *rig, control_vehicle_command_t command, size_t steps);
/* Invalid bindings, configuration and input must leave an existing command intact. */
static void vehicle_invalid(control_rig_t *rig);
/* Reject each invalid tuning value independently. */
static void vehicle_bad_config(control_t *control);
/* Exercise contact friction and read speed in the vehicle frame. */
static void vehicle_motion(control_rig_t *rig);
/* Reattaching the same body must restore walking controls. */
static void vehicle_reattach(control_rig_t *rig);
/* Hold a signed throttle through both speed limits and stop with the brakes. */
static void vehicle_speed(control_rig_t *rig);
/* Verify the steering rate and positive yaw from the initial -Z heading. */
static void vehicle_turn(control_rig_t *rig);
/* Release before any step, then roll back to the pending command. */
static void vehicle_latch(control_rig_t *rig);
/* Compare a scene-free prediction with the world-bound driver on the same input stream. */
static void vehicle_predict(control_rig_t *rig);
/* Check that a bad prediction leaves the last good state available for replay. */
static void vehicle_reject_prediction(void);
/* Advance the complete motion and compare the resulting world, not just the command. */
static bool vehicle_tick(control_rig_t *rig, uint64_t *hash);
/* Record the actual command stream, restore the initial state and replay every tick. */
static void vehicle_replay(control_rig_t *rig);

void test_vehicle_run(void)
{
    control_rig_t *rig = &test_vehicle_fixture;
    if (test_control_rig_init(rig)) {
        control_state_t walker = {0};
        control_state_t start = {0};
        if (test_check(control_save(&rig->control, &walker) == CONTROL_OK &&
                       control_vehicle_bind(&rig->control, VEHICLE_CFG) == CONTROL_OK &&
                       control_save(&rig->control, &start) == CONTROL_OK, "bind vehicle")) {
            test_check(control_restore(&rig->control, &walker) == CONTROL_ERR_ARG,
                       "reject a walking checkpoint on the same body");
            vehicle_invalid(rig);
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset input");
            vehicle_speed(rig);
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset speed");
            vehicle_motion(rig);
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset motion");
            vehicle_turn(rig);
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset steering");
            vehicle_latch(rig);
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset latch");
            vehicle_predict(rig);
            vehicle_reject_prediction();
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset prediction");
            vehicle_replay(rig);
            control_vehicle_cfg_t cfg = VEHICLE_CFG;
            cfg.steer_positive_right = true;
            test_check(control_restore(&rig->control, &start) == CONTROL_OK &&
                       control_vehicle_bind(&rig->control, cfg) == CONTROL_OK &&
                       vehicle_drive(rig, VEHICLE_STREAM[1], 1) &&
                       rig->physics.bodies[rig->body].velocity_mps.x > 0,
                       "right-positive map turns right");
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset map");
            vehicle_replay(rig);
            test_check(control_restore(&rig->control, &start) == CONTROL_OK, "reset playback");
            vehicle_reattach(rig);
        }
    }
    test_control_rig_deinit(rig);
}

static void vehicle_input(input_t *input, control_vehicle_command_t command)
{
    input_script_axis(input, GAS, command.throttle);
    input_script_axis(input, BRAKE, command.brake);
    input_script_axis(input, PARK, command.parking_brake ? 1 : 0);
    input_script_axis(input, STEER, command.steer);
}

static bool vehicle_drive(control_rig_t *rig, control_vehicle_command_t command, size_t steps)
{
    vehicle_input(&rig->input, command);
    if (control_latch(&rig->control) != CONTROL_OK)
        return false;
    for (size_t i = 0; i < steps; ++i) {
        if (control_drive(&rig->control, VEHICLE_DT_S) != CONTROL_OK)
            return false;
    }
    return true;
}

static void vehicle_invalid(control_rig_t *rig)
{
    control_t *control = &rig->control;
    test_check(vehicle_drive(rig, (control_vehicle_command_t){.throttle = 1}, 0),
               "initial vehicle sample");
    vehicle_bad_config(control);
    control_vehicle_cfg_t invalid = VEHICLE_CFG;
    invalid.steer_limit_rad = 2;
    test_check(control_vehicle_bind(control, invalid) == CONTROL_ERR_ARG, "singular steering");
    invalid = VEHICLE_CFG;
    invalid.actions.steer = INPUT_MAX_ACTIONS;
    test_check(control_vehicle_bind(control, invalid) == CONTROL_ERR_ARG, "missing action");
    const struct {
        size_t action;
        float value;
    } samples[] = {
        {GAS, NAN}, {GAS, 2}, {STEER, 1.5f}, {BRAKE, -0.5f}, {BRAKE, 1.5f}, {PARK, -1}
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        vehicle_input(&rig->input, (control_vehicle_command_t){0});
        input_script_axis(&rig->input, samples[i].action, samples[i].value);
        const control_vehicle_command_t *cmd = &control->vehicle.command;
        test_check(control_latch(control) == CONTROL_ERR_ARG && control->vehicle.pending &&
                   cmd->throttle == 1 && cmd->brake == 0 && cmd->steer == 0 &&
                   !cmd->parking_brake, "bad sample preserves latched command");
    }
}

static void vehicle_bad_config(control_t *control)
{
    control_vehicle_cfg_t cfg = VEHICLE_CFG;
    float *fields[] = {
        &cfg.wheelbase_m, &cfg.accel_mps2, &cfg.brake_mps2, &cfg.parking_brake_mps2,
        &cfg.max_speed_mps, &cfg.reverse_mps, &cfg.steer_limit_rad, &cfg.steer_rate_rad_s,
        &cfg.drag_mps2
    };
    const float bad[] = {0, -1, NAN, INFINITY};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        for (size_t j = 0; j < sizeof(bad) / sizeof(bad[0]); ++j) {
            if (fields[i] == &cfg.drag_mps2 && bad[j] == 0)
                continue;
            cfg = VEHICLE_CFG;
            *fields[i] = bad[j];
            test_check(control_vehicle_bind(control, cfg) == CONTROL_ERR_ARG,
                       "reject invalid vehicle tuning");
        }
    }
}

static void vehicle_motion(control_rig_t *rig)
{
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    test_check(vehicle_drive(rig, VEHICLE_STREAM[0], 1) && body->velocity_mps.z == -2 &&
               physics_step(&rig->physics, &rig->terrain, VEHICLE_DT_S) == PHYSICS_OK &&
               body->on_ground && test_near(body->velocity_mps.z, -2) &&
               test_near(body->velocity_mps.x, 0),
               "ground contact leaves vehicle drag to the controller");
    vec3_t heading = vec_make(0, MAT_PI * 0.5f, 0);
    test_check(scene_set_euler(&rig->scene, rig->node, heading) == SCENE_OK &&
               physics_set_velocity(&rig->physics, rig->body, vec_make(-4, 0, 0)) == PHYSICS_OK &&
               vehicle_drive(rig, (control_vehicle_command_t){0}, 1) &&
               test_near(body->velocity_mps.x, -3.5f) && test_near(body->velocity_mps.z, 0),
               "coast along a quarter turn");
}

static void vehicle_reattach(control_rig_t *rig)
{
    control_vehicle_cfg_t cfg = VEHICLE_CFG;
    cfg.actions.throttle = CONTROL_TEST_ACTIONS;
    control_t *control = &rig->control;
    test_check(control_vehicle_bind(control, cfg) == CONTROL_OK &&
               control_attach(control, rig->node, rig->body, CONTROL_DRIVE_PHYSICS) == CONTROL_OK &&
               !control->vehicle_enabled, "reattaching restores walking mode");
    vehicle_input(&rig->input, (control_vehicle_command_t){0});
    input_script_axis(&rig->input, cfg.actions.throttle, 1);
    scene_update(&rig->scene);
    test_check(control_latch(control) == CONTROL_OK &&
               control_drive(control, VEHICLE_DT_S) == CONTROL_OK &&
               test_near_vec(rig->physics.bodies[rig->body].velocity_mps, vec_zero()),
               "walking ignores vehicle-only throttle");
}

static void vehicle_speed(control_rig_t *rig)
{
    const control_vehicle_command_t gas = {.throttle = 1};
    const control_vehicle_command_t stop = {.brake = 1};
    const control_vehicle_command_t reverse = {.throttle = -1};
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    test_check(physics_set_velocity(&rig->physics, rig->body, vec_make(0, 7, 0)) == PHYSICS_OK &&
               vehicle_drive(rig, gas, 1) && body->velocity_mps.z == -2 &&
               body->velocity_mps.y == 7, "accelerate along -Z and preserve vertical velocity");
    test_check(vehicle_drive(rig, gas, 3) && body->velocity_mps.z == -5,
               "held throttle reaches forward cap");
    test_check(vehicle_drive(rig, (control_vehicle_command_t){.brake = 0.5f}, 1) &&
               body->velocity_mps.z == -3.5f &&
               control_drive(&rig->control, VEHICLE_DT_S) == CONTROL_OK &&
               body->velocity_mps.z == -2, "service brake holds across two steps");
    test_check(vehicle_drive(rig, gas, 2) && body->velocity_mps.z == -5 &&
               vehicle_drive(rig, (control_vehicle_command_t){.parking_brake = true}, 1) &&
               body->velocity_mps.z == -1 &&
               control_drive(&rig->control, VEHICLE_DT_S) == CONTROL_OK &&
               body->velocity_mps.z == 0, "parking brake holds across two steps");
    test_check(vehicle_drive(rig, gas, 3) && body->velocity_mps.z == -5, "accelerate again");
    test_check(vehicle_drive(rig, (control_vehicle_command_t){0}, 1) &&
               body->velocity_mps.z == -4.5f, "rolling drag");
    test_check(vehicle_drive(rig, stop, 1) && body->velocity_mps.z == -1.5f,
               "service braking rate");
    test_check(vehicle_drive(rig, stop, 2) && body->velocity_mps.z == 0,
               "braking cannot reverse");
    test_check(vehicle_drive(rig, reverse, 2) && body->velocity_mps.z == 3,
               "separate reverse speed limit");
    test_check(vehicle_drive(rig, stop, 2) && body->velocity_mps.z == 0,
               "braking in reverse stops at zero");
}

static void vehicle_turn(control_rig_t *rig)
{
    vec3_t wall = vec_make(1, 0, 2);
    test_check(control_vehicle_moved(wall, wall, 0.7f) == 0 &&
               control_vehicle_moved(wall, vec_make(1, 5, 4), 0) == -2 &&
               test_near(control_vehicle_moved(wall, vec_make(-2, 1, 3), 1.5707963f), 3),
               "wheel roll ignores blocked, vertical and lateral motion");
    const control_vehicle_command_t left = {.throttle = 1, .steer = 1};
    const control_vehicle_state_t *state = &rig->control.vehicle;
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    vec3_t angles = vec_zero();
    test_check(vehicle_drive(rig, left, 1) && state->steer_rad == 0.25f &&
               state->distance_m == 0.5f, "steering rate and signed travel");
    test_check(scene_euler(&rig->scene, &angles, rig->node) == SCENE_OK &&
               test_near(angles.y, 0.25f * tanf(0.25f)) && body->velocity_mps.x < 0 &&
               body->velocity_mps.z < 0, "positive bicycle yaw turns left");
    test_check(vehicle_drive(rig, left, 2) && state->steer_rad == VEHICLE_CFG.steer_limit_rad,
               "steering stops at the configured limit");
}

static void vehicle_latch(control_rig_t *rig)
{
    control_state_t pending = {0};
    control_t *control = &rig->control;
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    test_check(vehicle_drive(rig, (control_vehicle_command_t){.throttle = 1}, 0) &&
               control_drive(control, 0) == CONTROL_OK &&
               vehicle_drive(rig, (control_vehicle_command_t){0}, 1) &&
               body->velocity_mps.z == -2, "released throttle survives a zero-step frame");
    test_check(control_drive(control, VEHICLE_DT_S) == CONTROL_OK && body->velocity_mps.z == -1.5f,
               "consume released throttle only once");
    input_script_press(&rig->input, PARK, true);
    test_check(vehicle_drive(rig, (control_vehicle_command_t){.throttle = 1}, 0),
               "latch parking brake edge");
    input_script_press(&rig->input, PARK, false);
    test_check(control_latch(control) == CONTROL_OK &&
               control_save(control, &pending) == CONTROL_OK, "save pending edge");
    test_check(control_drive(control, VEHICLE_DT_S) == CONTROL_OK && body->velocity_mps.z == 0 &&
               control_drive(control, VEHICLE_DT_S) == CONTROL_OK && body->velocity_mps.z == -2,
               "parking brake overrides throttle for one tick");
    test_check(control_restore(control, &pending) == CONTROL_OK &&
               control_drive(control, VEHICLE_DT_S) == CONTROL_OK && body->velocity_mps.z == 0,
               "restore pending brake");
    control_vehicle_command_t tap = {.steer = 1, .brake = 1};
    control_vehicle_command_t hold = {.throttle = 0.5f};
    test_check(vehicle_drive(rig, tap, 0) && vehicle_drive(rig, hold, 1) &&
               control->vehicle.steer_rad > 0 && control->vehicle.command.steer == 0 &&
               control->vehicle.command.brake == 0 && control->vehicle.command.throttle == 0.5f &&
               control_drive(control, VEHICLE_DT_S) == CONTROL_OK &&
               control->vehicle.steer_rad == 0 && body->velocity_mps.z == -1,
               "only held channels repeat after mixed steering and brake taps");
}

static void vehicle_predict(control_rig_t *rig)
{
    control_t *control = &rig->control;
    control_vehicle_motion_t motion = {0};
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    for (size_t i = 0; i < VEHICLE_TICKS; ++i) {
        vec3_t angles = vec_zero();
        control_vehicle_command_t command = VEHICLE_STREAM[i];
        test_check(vehicle_drive(rig, command, 1) &&
                   control_vehicle_advance(&motion, &VEHICLE_CFG, command, VEHICLE_DT_S) ==
                       CONTROL_OK && scene_euler(&rig->scene, &angles, rig->node) == SCENE_OK &&
                   test_near(angles.y, motion.yaw_rad) && test_near_vec(motion.velocity_mps,
                                                                        body->velocity_mps) &&
                   test_near(motion.steer_rad, control->vehicle.steer_rad) &&
                   test_near(motion.distance_m, control->vehicle.distance_m),
                   "prediction matches the attached driver at each tick");
    }
    control_vehicle_command_t first = {0};
    control_vehicle_command_t next = {0};
    test_check(vehicle_drive(rig, VEHICLE_STREAM[1], 0) &&
               vehicle_drive(rig, VEHICLE_STREAM[0], 0) &&
               control_vehicle_take(control, &first) == CONTROL_OK &&
               control_vehicle_take(control, &next) == CONTROL_OK &&
               first.steer == 1 && next.steer == 0 && first.throttle == 1 && next.throttle == 1,
               "predicted commands consume taps once while repeating held channels");
}

static void vehicle_reject_prediction(void)
{
    control_vehicle_motion_t motion = {.velocity_mps = {.y = 1}, .steer_rad = 0.2f};
    control_vehicle_command_t gas = {.throttle = 1};
    control_vehicle_command_t bad = {.brake = -1};
    control_vehicle_cfg_t cfg = VEHICLE_CFG;
    cfg.wheelbase_m = 0;
    test_check(control_vehicle_advance(&motion, &VEHICLE_CFG, gas, 0) == CONTROL_OK &&
               control_vehicle_advance(&motion, &VEHICLE_CFG, gas, NAN) == CONTROL_ERR_ARG &&
               control_vehicle_advance(&motion, &VEHICLE_CFG, bad, 1) == CONTROL_ERR_ARG &&
               control_vehicle_advance(&motion, &cfg, gas, 1) == CONTROL_ERR_ARG &&
               motion.distance_m == 0 && motion.steer_rad == 0.2f && motion.yaw_rad == 0 &&
               test_near_vec(motion.velocity_mps, vec_up()),
               "invalid or paused prediction leaves the snapshot intact");
}

static bool vehicle_tick(control_rig_t *rig, uint64_t *hash)
{
    return control_drive(&rig->control, VEHICLE_DT_S) == CONTROL_OK &&
           physics_step(&rig->physics, &rig->terrain, VEHICLE_DT_S) == PHYSICS_OK &&
           replay_hash(&rig->physics, hash) == REPLAY_OK;
}

static void vehicle_replay(control_rig_t *rig)
{
    replay_t replay = {0};
    replay_step_t storage[VEHICLE_TICKS];
    uint64_t hashes[VEHICLE_TICKS];
    replay_config_t cfg = {.step_s = VEHICLE_DT_S, .actions = VEHICLE_ACTION_COUNT};
    control_state_t start = {0};
    input_t recorded = {0};
    input_script_enable(&recorded, true);
    if (!test_check(replay_init(&replay, storage, VEHICLE_TICKS, cfg) == REPLAY_OK &&
                    control_save(&rig->control, &start) == CONTROL_OK, "start vehicle recording"))
        return;
    for (size_t i = 0; i < VEHICLE_TICKS; ++i) {
        if (!test_check(vehicle_drive(rig, VEHICLE_STREAM[i], 0), "sample vehicle command"))
            return;
        vehicle_input(&recorded, rig->control.vehicle.command);
        if (!test_check(replay_record(&replay, &recorded, (replay_look_t){0}) == REPLAY_OK &&
                        vehicle_tick(rig, &hashes[i]), "record and simulate vehicle tick"))
            return;
    }
    float distance = rig->control.vehicle.distance_m;
    if (!test_check(control_restore(&rig->control, &start) == CONTROL_OK, "rewind vehicle"))
        return;
    for (size_t i = 0; i < VEHICLE_TICKS; ++i) {
        uint64_t hash = 0;
        replay_look_t look = {0};
        test_check(replay_apply(&replay, &rig->input, &look, i) == REPLAY_OK &&
                   control_latch(&rig->control) == CONTROL_OK && vehicle_tick(rig, &hash) &&
                   hash == hashes[i], "replay vehicle pose and velocity at each tick");
    }
    test_check(rig->control.vehicle.distance_m == distance, "replay signed travel");
}
