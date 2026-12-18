/* test_control.c: mouse look, the jump latch, and free flight. */

#include <math.h>

#include "nn3d/path.h"
#include "nn3d/replay.h"
#include "control_rig.h"
#include "test.h"

const float CONTROL_TEST_STEP_S = 1.0f / 60.0f;
const float CONTROL_TEST_RADIUS_M = 0.5f;

enum {
    CONTROL_TEST_LIVE_STEPS = 4,
    CONTROL_TEST_SETTLE_STEPS = 120,
    CONTROL_TEST_ACCEL_STEPS = 60,
    CONTROL_TEST_CRUISE_STEPS = 10,
    CONTROL_TEST_TURN_STEPS = 30,
    CONTROL_TEST_COAST_STEPS = 120,
    CONTROL_TEST_RAMP_STEPS = 120,
    CONTROL_TEST_FLIGHT_STEPS = 120,
    CONTROL_TEST_COYOTE_STEPS = 4,
    CONTROL_TEST_BUFFER_STEPS = 3,
    CONTROL_TEST_LEDGE_GRID = 5,
    CONTROL_TEST_RAMP_GRID = 33
};

static const float CONTROL_TEST_GROUND_CELL_M = 8.0f;
static const float CONTROL_TEST_LOOK_PX = 100.0f;
static const float CONTROL_TEST_HUGE_PX = 100000.0f;

static const float CONTROL_TEST_TARGET_FRACTION = 0.95f;
static const float CONTROL_TEST_RELATIVE_ERROR = 0.05f;
static const float CONTROL_TEST_TURN_FRACTION = 0.9f;
static const float CONTROL_TEST_SPEED_EPS_MPS = 0.00001f;
static const float CONTROL_TEST_JUMP_CUT = 0.5f;
static const float CONTROL_TEST_HALF = 0.5f;
static const float CONTROL_TEST_LEDGE_GRADE = 2.0f;
static const float CONTROL_TEST_WALK_GRADE = 0.5f;
static const float CONTROL_TEST_STEEP_GRADE = 1.5f;
static const float CONTROL_TEST_CREST_START_M = -2.0f;
static const float CONTROL_TEST_SLOPE_LIMIT_RAD = 0.8f;
static const float CONTROL_TEST_RAMP_SPEED_MPS = 4.0f;

static const control_tuning_t CONTROL_TEST_TUNING = {
    .accel_mps2 = 20.0f,
    .jump_mps = 5.0f,
    .fly_mps = 6.0f,
    .yaw_per_px = 0.01f,
    .pitch_per_px = 0.01f,
    .pitch_limit_rad = 1.0f
};

static const input_axis_bind_t CONTROL_TEST_HELD = {
    .action = CONTROL_TEST_JUMP, .source = INPUT_SOURCE_KEYS, .positive = INPUT_KEY_SPACE
};
static const input_edge_bind_t CONTROL_TEST_EDGE = {
    .action = CONTROL_TEST_JUMP, .key = INPUT_KEY_SPACE
};

typedef struct {
    replay_t replay;
    replay_step_t storage[CONTROL_TEST_LIVE_STEPS];
    uint64_t hashes[CONTROL_TEST_LIVE_STEPS];
    vec3_t angles;
} control_test_recording_t;

typedef struct {
    float mouse_x;
    bool jump;
    size_t steps;
} control_test_frame_t;

/* Position advances only on fixed steps. Every frame supplies fresh mouse motion. */
typedef struct {
    bool step;
    float position_x;
    float alpha;
    float expected_x;
} control_look_frame_t;

static const control_look_frame_t CONTROL_LOOK_FRAMES[] = {
    {.step = true, .position_x = 8, .alpha = 0.25f, .expected_x = 2},
    {.step = false, .position_x = 8, .alpha = 0.75f, .expected_x = 6},
    {.step = true, .position_x = 16, .alpha = 0, .expected_x = 8}
};

/* Controller cases run serially and initialize the rig on each use. Keep its
 * scene and physics world off the WebAssembly test stack. */
static control_rig_t test_control_fixture;
static scene_t test_control_view;

/* Runs fixed physics steps with the controller driving. */
static bool test_control_step(control_rig_t *rig, size_t steps);

/* A jump pressed on a frame that runs no step still happens on the next. */
static void test_control_jump_latch(void);

/* Mouse right turns the body right, which decreases yaw. */
static void test_control_look(void);

/* Frame-driven mouse rotation is immediate while fixed-step position still interpolates. */
static void test_control_between_steps(void);

/* The same held stick and one mouse delta give the same rotation at two rates. */
static void test_control_pad(void);

/* Drive a borrowed free node using only the forward stick binding. */
static void test_control_pad_drive(control_rig_t *rig, size_t node);

/* Integrate one second of stick look on a borrowed rig at a given frame rate. */
static void test_control_pad_rate(control_rig_t *rig, size_t node, size_t rate);

/* Kinematic flight moves along the view and clamps pitch. */
static void test_control_free(void);

/* Unattached and NULL controllers are rejected. */
static void test_control_errors(void);

/* Reuse of the controller's bound slots must not steer their replacement occupants. */
static void test_control_replaced(void);

/* Captures live keyboard and mouse input, then compares a new world's playback tick by tick. */
static void test_control_replay(const char *dir);

/* Records a short session with a zero-step frame and a two-step frame. */
static bool test_control_record(control_rig_t *rig, control_test_recording_t *take);

/* Applies live frame input before recording the state consumed by each step. */
static bool test_control_record_frame(control_rig_t *rig, control_test_recording_t *take,
                                      control_test_frame_t frame);

/* Plays a saved session with one step per frame and compares the live hashes. */
static bool test_control_play(control_rig_t *rig, const control_test_recording_t *take);

/* Compare forward acceleration and two-stage coasting with their continuous solutions. */
static void test_control_speed(void);
/* Approach the target from rest and steer diagonally without losing momentum. */
static void test_control_turn(control_rig_t *rig);
/* Coast from full speed through the speed-dependent and constant braking phases. */
static void test_control_coast(control_rig_t *rig);
/* Check independent air steering and friction, including excess momentum. */
static void test_control_air(control_rig_t *rig);
/* Check argument errors, immediate presses and expiry of the public action buffer. */
static void test_control_pending(void);
/* Replace the flat test ground with a centred ramp or two slopes meeting at a crest. */
static terrain_status_t test_control_terrain(control_rig_t *rig, size_t grid, float grade,
                                             bool crest);
/* Traverse a ramp or crest under constant input. */
static void test_control_ramp(float grade, bool crest);
/* Leaving support must allow vertical launches and air steering over steep terrain. */
static void test_control_departure(void);
/* Latch one scripted edge with a separately recorded held state. */
static void test_control_press(control_rig_t *rig, bool held);
/* Try the edge on the given airborne step after walking off a support. */
static void test_control_coyote(size_t delay);
/* Fall at known speed and check the exact step that consumes the buffered action. */
static void test_control_buffer(size_t delay);
/* Measure the height and duration of a shaped jump. */
static float test_control_arc(bool held);
/* Verify the held axis, one release cut, gravity phases and v1 playback at a new frame rate. */
static void test_control_jump_replay(void);

void test_control_run(const char *dir)
{
    test_control_replay(dir);
    test_control_replaced();
    test_control_jump_latch();
    test_control_look();
    test_control_pad();
    test_control_between_steps();
    test_control_free();
    test_control_errors();
    test_control_speed();
    test_control_ramp(CONTROL_TEST_WALK_GRADE, false);
    test_control_ramp(CONTROL_TEST_STEEP_GRADE, false);
    test_control_ramp(CONTROL_TEST_WALK_GRADE, true);
    test_control_departure();
    test_control_pending();
    for (size_t delay = 1; delay <= CONTROL_TEST_COYOTE_STEPS + 1; ++delay)
        test_control_coyote(delay);
    test_control_buffer(CONTROL_TEST_BUFFER_STEPS);
    test_control_buffer(CONTROL_TEST_BUFFER_STEPS + 1);
    test_control_jump_replay();
    float full = test_control_arc(true);
    float tap = test_control_arc(false);
    float ratio = CONTROL_TEST_JUMP_CUT * CONTROL_TEST_JUMP_CUT;
    test_check(full > 0 && fabsf(tap / full - ratio) < ratio * CONTROL_TEST_RELATIVE_ERROR,
               "half launch speed gives a quarter of the height within five percent");
}

bool test_control_rig_init(control_rig_t *rig)
{
    input_map_t no_binds = { .axes = NULL, .axis_count = 0, .edges = NULL, .edge_count = 0 };
    vec3_t start = vec_make(0.0f, CONTROL_TEST_RADIUS_M, 0.0f);

    rig->terrain = (terrain_t){ .height_m = NULL };
    bool built = input_init(&rig->input, no_binds) == INPUT_OK
              && scene_init(&rig->scene) == SCENE_OK
              && physics_init(&rig->physics, &rig->scene) == PHYSICS_OK
              && terrain_init_flat(&rig->terrain, TERRAIN_MIN_GRID, CONTROL_TEST_GROUND_CELL_M,
                                   0.0f) == TERRAIN_OK
              && test_add_root(&rig->scene, &rig->node, start);
    if (!test_check(built, "control rig"))
        return false;

    control_cfg_t cfg = {
        .scene = &rig->scene,
        .physics = &rig->physics,
        .input = &rig->input,
        .actions = {
            .forward = CONTROL_TEST_FORWARD, .strafe = CONTROL_TEST_STRAFE,
            .rise = CONTROL_TEST_RISE, .look_x = CONTROL_TEST_LOOK_X,
            .look_y = CONTROL_TEST_LOOK_Y, .jump = CONTROL_TEST_JUMP
        },
        .tuning = CONTROL_TEST_TUNING
    };
    input_script_enable(&rig->input, true);
    built = control_init(&rig->control, cfg) == CONTROL_OK && test_control_add_player(rig);
    if (!test_check(built, "control rig body"))
        return false;
    return test_check(test_control_step(rig, (size_t)CONTROL_TEST_SETTLE_STEPS), "rig settles");
}

void test_control_rig_deinit(control_rig_t *rig)
{
    terrain_deinit(&rig->terrain);
}

bool test_control_add_player(control_rig_t *rig)
{
    physics_desc_t desc = {
        .node = rig->node,
        .shape = PHYSICS_SHAPE_SPHERE,
        .radius_m = CONTROL_TEST_RADIUS_M,
        .inverse_mass = 1.0f
    };
    return physics_add(&rig->physics, &rig->body, desc) == PHYSICS_OK &&
           control_attach(&rig->control, rig->node, rig->body, CONTROL_DRIVE_PHYSICS) == CONTROL_OK;
}

static void test_control_speed(void)
{
    control_rig_t *rig = &test_control_fixture;
    if (test_control_rig_init(rig)) {
        control_tuning_t *t = &rig->control.cfg.tuning;
        t->max_speed_mps = 6;
        t->accel_mps2 = 12;
        t->friction = 2;
        t->stop_speed_mps = 3;
        test_control_turn(rig);
        test_control_coast(rig);
        test_control_air(rig);
    }
    test_control_rig_deinit(rig);
}

static void test_control_turn(control_rig_t *rig)
{
    const control_tuning_t *t = &rig->control.cfg.tuning;
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    input_script_axis(&rig->input, CONTROL_TEST_FORWARD, 1);
    float threshold = CONTROL_TEST_TARGET_FRACTION * t->max_speed_mps;
    size_t steps = 0;
    while (steps < CONTROL_TEST_ACCEL_STEPS && vec_length(body->velocity_mps) < threshold) {
        test_check(test_control_step(rig, 1), "accelerate toward target");
        ++steps;
    }
    float target = threshold / t->accel_mps2;
    float error = fabsf((float)steps * CONTROL_TEST_STEP_S / target - 1);
    test_check(error < CONTROL_TEST_RELATIVE_ERROR, "time to 95 percent of top speed");
    test_check(test_control_step(rig, CONTROL_TEST_CRUISE_STEPS), "reach target speed");
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 1);
    float min_speed = t->max_speed_mps * CONTROL_TEST_TURN_FRACTION;
    for (size_t i = 0; i < CONTROL_TEST_TURN_STEPS; ++i) {
        test_check(test_control_step(rig, 1), "steer diagonally");
        float speed = vec_length(body->velocity_mps);
        test_check(speed <= t->max_speed_mps + CONTROL_TEST_SPEED_EPS_MPS && speed >= min_speed,
                   "turn preserves speed under cap");
    }
    test_check(body->velocity_mps.x > 0, "turn changes heading");
}

static void test_control_coast(control_rig_t *rig)
{
    const control_tuning_t *t = &rig->control.cfg.tuning;
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    input_script_axis(&rig->input, CONTROL_TEST_FORWARD, 0);
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 0);
    vec3_t start = rig->scene.nodes[rig->node].position;
    test_check(test_control_step(rig, CONTROL_TEST_COAST_STEPS), "coast to rest");
    float distance = vec_length(vec_sub(rig->scene.nodes[rig->node].position, start));
    float expected = (t->max_speed_mps - t->stop_speed_mps * CONTROL_TEST_HALF) / t->friction;
    test_check(vec_length(body->velocity_mps) == 0 &&
               fabsf(distance / expected - 1) < CONTROL_TEST_RELATIVE_ERROR,
               "one friction owner matches analytic stopping distance");
}

static void test_control_air(control_rig_t *rig)
{
    control_tuning_t *t = &rig->control.cfg.tuning;
    physics_body_t *body = &rig->physics.bodies[rig->body];
    body->on_ground = false;
    t->air_accel_mps2 = 3;
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 1);
    test_check(test_control_step(rig, 1) && test_near(body->velocity_mps.x, 0.05f),
               "air acceleration differs from ground acceleration");
    t->air_friction = 3;
    t->air_stop_speed_mps = 2;
    body->velocity_mps.x = 1;
    body->on_ground = false;
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 0);
    test_check(test_control_step(rig, 1) && test_near(body->velocity_mps.x, 0.9f),
               "air stop speed drives low-speed friction");
    body->velocity_mps.x = 9;
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 1);
    test_check(test_control_step(rig, 1) && test_near(body->velocity_mps.x, 8.7f),
               "external momentum above the target decays under input");
}

static void test_control_pending(void)
{
    control_buffer_t buffer = {.remaining = 1};
    bool pending = false;
    test_check(control_buffer_step(NULL, &pending, true, 1) == CONTROL_ERR_ARG && !pending,
               "missing buffer leaves the result untouched");
    test_check(control_buffer_step(&buffer, NULL, false, 1) == CONTROL_ERR_ARG &&
               buffer.remaining == 1, "missing result cannot spend a press");
    test_check(control_buffer_step(&buffer, &pending, false, 1) == CONTROL_OK && pending &&
               buffer.remaining == 0, "last buffered step still reports the press");
    test_check(control_buffer_step(&buffer, &pending, false, 1) == CONTROL_OK && !pending,
               "empty buffer has no pending press");
    test_check(control_buffer_step(&buffer, &pending, true, 0) == CONTROL_OK && pending &&
               buffer.remaining == 0, "zero duration still delivers the current edge");
}

static void test_control_departure(void)
{
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    control_tuning_t *t = &rig->control.cfg.tuning;
    t->snap_m = 0.12f;
    t->slope_limit_rad = CONTROL_TEST_SLOPE_LIMIT_RAD;
    t->max_speed_mps = CONTROL_TEST_RAMP_SPEED_MPS;
    t->air_accel_mps2 = 12;
    physics_body_t *body = &rig->physics.bodies[rig->body];
    test_check(test_control_step(rig, 1) && body->on_ground, "snap to flat ground");
    test_check(physics_set_velocity(&rig->physics, rig->body, vec_make(0, 3, 0)) == PHYSICS_OK &&
               test_control_step(rig, 1) && !body->on_ground && body->velocity_mps.y > 0,
               "ground following releases an upward launch");

    terrain_status_t status = test_control_terrain(rig, CONTROL_TEST_LEDGE_GRID,
                                                    CONTROL_TEST_LEDGE_GRADE, false);
    if (!test_check(status == TERRAIN_OK, "ledge"))
        return;
    body->on_ground = true;
    body->velocity_mps = vec_zero();
    test_check(test_control_step(rig, 1) && !body->on_ground &&
               test_near(vec_length(body->ground_normal), 0), "reject a steep snap across a gap");
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 1);
    test_check(test_control_step(rig, 1) && test_near(body->velocity_mps.x, 0.2f),
               "a rejected snap does not block uphill steering in midair");
    test_control_rig_deinit(rig);
}

static terrain_status_t test_control_terrain(control_rig_t *rig, size_t grid, float grade,
                                             bool crest)
{
    terrain_t *terrain = &rig->terrain;
    terrain_deinit(terrain);
    terrain_status_t status = terrain_init_flat(terrain, grid, 1, 0);
    if (status != TERRAIN_OK)
        return status;
    float centre = (float)(grid - 1) * CONTROL_TEST_HALF;
    for (size_t i = 0; i < grid * grid; ++i) {
        float x = (float)(i % grid) - centre;
        terrain->height_m[i] = grade * (crest ? -fabsf(x) : x);
    }
    return TERRAIN_OK;
}

static void test_control_ramp(float grade, bool crest)
{
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    terrain_status_t status = test_control_terrain(rig, CONTROL_TEST_RAMP_GRID, grade, crest);
    if (!test_check(status == TERRAIN_OK, "ramp"))
        return;
    float start = crest ? CONTROL_TEST_CREST_START_M : 0;
    vec3_t p = vec_make(start, start * grade + CONTROL_TEST_RADIUS_M, 0);
    test_check(scene_set_position(&rig->scene, rig->node, p) == SCENE_OK, "start on slope");
    control_tuning_t *t = &rig->control.cfg.tuning;
    t->max_speed_mps = CONTROL_TEST_RAMP_SPEED_MPS;
    t->air_accel_mps2 = 20;
    t->slope_limit_rad = CONTROL_TEST_SLOPE_LIMIT_RAD;
    t->snap_m = 0.15f;
    test_check(test_control_step(rig, 1), "sample ground normal");
    input_script_axis(&rig->input, CONTROL_TEST_STRAFE, 1);
    physics_body_t *body = &rig->physics.bodies[rig->body];
    for (size_t i = 0; i < CONTROL_TEST_RAMP_STEPS; ++i) {
        test_check(test_control_step(rig, 1), "walk slope");
        if (grade == CONTROL_TEST_STEEP_GRADE)
            test_check(rig->scene.nodes[rig->node].position.x <= start, "no uphill acceleration");
        else
            test_check(body->on_ground, "stay grounded across crest");
    }
    float end = rig->scene.nodes[rig->node].position.x;
    float relative = vec_length(body->velocity_mps) / t->max_speed_mps;
    if (grade == CONTROL_TEST_STEEP_GRADE)
        test_check(end < start && !body->on_ground, "steep terrain slides");
    else
        test_check(end > 0 && fabsf(relative - 1) < CONTROL_TEST_RELATIVE_ERROR,
                   "walkable uphill and downhill speeds match flat within five percent");
    test_control_rig_deinit(rig);
}

static void test_control_press(control_rig_t *rig, bool held)
{
    input_script_axis(&rig->input, CONTROL_TEST_JUMP, held ? 1.0f : 0.0f);
    input_script_press(&rig->input, CONTROL_TEST_JUMP, true);
    test_check(control_latch(&rig->control) == CONTROL_OK, "latch action");
    input_script_press(&rig->input, CONTROL_TEST_JUMP, false);
    test_check(control_latch(&rig->control) == CONTROL_OK, "zero-step frame");
}

static void test_control_jump_replay(void)
{
    input_map_t map = {
        .axes = &CONTROL_TEST_HELD, .axis_count = 1, .edges = &CONTROL_TEST_EDGE, .edge_count = 1
    };
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    control_tuning_t t = CONTROL_TEST_TUNING;
    t.jump_cut = CONTROL_TEST_JUMP_CUT;
    t.rise_gravity = 1.5f;
    t.apex_speed_mps = 6;
    t.apex_gravity = 0.5f;
    t.snap_m = 0.2f;
    rig->control.cfg.tuning = t;
    replay_config_t config = {.step_s = CONTROL_TEST_STEP_S, .actions = CONTROL_TEST_ACTIONS};
    control_test_recording_t take = {0};
    bool recorded = input_init(&rig->input, map) == INPUT_OK &&
                    replay_init(&take.replay, take.storage, CONTROL_TEST_LIVE_STEPS, config)
                    == REPLAY_OK &&
                    test_control_record_frame(rig, &take, (control_test_frame_t){0, true, 2});
    float delta = rig->physics.gravity_mps2.y * CONTROL_TEST_STEP_S;
    float vy = t.jump_mps + t.apex_gravity * delta;
    test_check(recorded && test_near(rig->physics.bodies[rig->body].velocity_mps.y, vy),
               "held jump uses apex scale without snapping");
    recorded = recorded &&
               test_control_record_frame(rig, &take, (control_test_frame_t){0, false, 2});
    vy = vy * t.jump_cut + 2 * t.rise_gravity * delta;
    test_check(recorded && test_near(rig->physics.bodies[rig->body].velocity_mps.y, vy),
               "release cuts once, then rise gravity applies");
    test_control_rig_deinit(rig);
    if (test_control_rig_init(rig)) {
        rig->control.cfg.tuning = t;
        test_check(recorded && test_control_play(rig, &take), "held jump replay per tick");
    }
    test_control_rig_deinit(rig);
}

static void test_control_coyote(size_t delay)
{
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    rig->control.cfg.tuning.coyote_steps = CONTROL_TEST_COYOTE_STEPS;
    rig->control.cfg.tuning.jump_buffer_steps = CONTROL_TEST_BUFFER_STEPS;
    physics_body_t *body = &rig->physics.bodies[rig->body];
    test_check(scene_set_position(&rig->scene, rig->node, vec_make(0, 5, 0)) == SCENE_OK &&
               test_control_step(rig, delay) && !body->on_ground, "leave support");
    test_control_press(rig, true);
    test_check(test_control_step(rig, 1) &&
               (body->velocity_mps.y > 0) == (delay <= CONTROL_TEST_COYOTE_STEPS),
               "coyote boundary counts fixed steps");
    float vy = body->velocity_mps.y;
    test_control_press(rig, true);
    test_check(test_control_step(rig, 1) && body->velocity_mps.y < vy, "no second jump");
    test_control_rig_deinit(rig);
}

static void test_control_buffer(size_t delay)
{
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    rig->control.cfg.tuning.jump_buffer_steps = CONTROL_TEST_BUFFER_STEPS;
    physics_body_t *body = &rig->physics.bodies[rig->body];
    body->on_ground = false;
    body->velocity_mps.y = -1;
    rig->physics.gravity_mps2 = vec_zero();
    float y = CONTROL_TEST_RADIUS_M + (float)(delay + 1) * CONTROL_TEST_STEP_S;
    test_check(scene_set_position(&rig->scene, rig->node, vec_make(0, y, 0)) == SCENE_OK,
               "set approach height");
    test_control_press(rig, true);
    test_check(test_control_step(rig, delay) && body->velocity_mps.y < 0, "wait in flight");
    test_check(test_control_step(rig, 1) &&
               (body->velocity_mps.y > 0) == (delay == CONTROL_TEST_BUFFER_STEPS),
               "buffer fires at landing through the last eligible step");
    test_check(test_control_step(rig, 1) && !rig->control.jump_buffer.remaining,
               "clear spent or expired press");
    test_control_rig_deinit(rig);
}

static float test_control_arc(bool held)
{
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return 0;
    }
    rig->control.cfg.tuning.jump_cut = CONTROL_TEST_JUMP_CUT;
    rig->control.cfg.tuning.fall_gravity = 2;
    physics_body_t *body = &rig->physics.bodies[rig->body];
    test_control_press(rig, held);
    float height = 0;
    size_t up = 0;
    size_t down = 0;
    for (size_t i = 0; i < CONTROL_TEST_FLIGHT_STEPS; ++i) {
        test_check(test_control_step(rig, 1), "jump simulation");
        float y = rig->scene.nodes[rig->node].position.y - CONTROL_TEST_RADIUS_M;
        height = fmaxf(height, y);
        if (body->velocity_mps.y > 0)
            ++up;
        else
            ++down;
        if (body->on_ground)
            break;
    }
    test_check(body->on_ground && down < up, "fast fall shortens descent");
    test_control_rig_deinit(rig);
    return height;
}

static bool test_control_step(control_rig_t *rig, size_t steps)
{
    for (size_t step = 0; step < steps; step++) {
        scene_update(&rig->scene);
        if (control_drive(&rig->control, CONTROL_TEST_STEP_S) != CONTROL_OK)
            return false;
        if (physics_step(&rig->physics, &rig->terrain, CONTROL_TEST_STEP_S) != PHYSICS_OK)
            return false;
    }
    return true;
}

static void test_control_jump_latch(void)
{
    control_rig_t *rig = &test_control_fixture;
    vec3_t velocity = vec_zero();
    bool grounded = false;

    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    physics_grounded(&rig->physics, &grounded, rig->body);
    test_check(grounded, "sphere rests before the jump");

    /* Frame one: the press arrives but the frame is too short to step. */
    input_script_press(&rig->input, CONTROL_TEST_JUMP, true);
    test_check(control_latch(&rig->control) == CONTROL_OK, "latch");
    input_script_press(&rig->input, CONTROL_TEST_JUMP, false);

    /* Frame two: no press this frame, one step runs. */
    test_check(control_latch(&rig->control) == CONTROL_OK, "latch again");
    test_check(test_control_step(rig, 1), "step after latch");
    physics_velocity(&rig->physics, &velocity, rig->body);
    test_check(velocity.y > 0.0f, "jump survives a frame with no step");
    test_check(!rig->control.jump_latched, "latch is spent by the step");

    /* In the air a second press is spent without a second lift. */
    input_script_press(&rig->input, CONTROL_TEST_JUMP, true);
    control_latch(&rig->control);
    input_script_press(&rig->input, CONTROL_TEST_JUMP, false);
    test_check(test_control_step(rig, 1), "step in the air");
    test_check(!rig->control.jump_latched, "airborne press does not queue a jump");
    test_control_rig_deinit(rig);
}

static void test_control_look(void)
{
    control_rig_t *rig = &test_control_fixture;
    vec3_t euler = vec_zero();

    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    input_script_axis(&rig->input, CONTROL_TEST_LOOK_X, CONTROL_TEST_LOOK_PX);
    input_script_axis(&rig->input, CONTROL_TEST_LOOK_Y, CONTROL_TEST_LOOK_PX);
    test_check(control_look(&rig->control) == CONTROL_OK, "look");
    scene_euler(&rig->scene, &euler, rig->node);
    test_check(test_near(euler.y, -CONTROL_TEST_LOOK_PX * CONTROL_TEST_TUNING.yaw_per_px),
               "mouse right decreases yaw");
    test_check(test_near(euler.x, 0.0f), "a driven body does not pitch");
    test_control_rig_deinit(rig);
}

static void test_control_between_steps(void)
{
    control_rig_t *rig = &test_control_fixture;
    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    input_axis_bind_t mouse = { .action = CONTROL_TEST_LOOK_X, .source = INPUT_SOURCE_MOUSE_X };
    input_map_t map = { .axes = &mouse, .axis_count = 1 };
    input_status_t mapped = input_init(&rig->input, map);
    if (!test_check(mapped == INPUT_OK, "mouse input map")) {
        test_control_rig_deinit(rig);
        return;
    }
    for (size_t i = 0; i < sizeof(CONTROL_LOOK_FRAMES) / sizeof(CONTROL_LOOK_FRAMES[0]); i++) {
        control_look_frame_t frame = CONTROL_LOOK_FRAMES[i];
        if (frame.step) {
            scene_status_t saved = scene_snapshot(&rig->scene);
            vec3_t next = vec_make(frame.position_x, 0, 0);
            scene_status_t moved = scene_set_position(&rig->scene, rig->node, next);
            test_check(saved == SCENE_OK && moved == SCENE_OK, "fixed-step endpoints");
        }
        input_feed_motion(&rig->input, (input_motion_t){ .delta_x = 10 });
        control_status_t look = control_look(&rig->control);
        scene_status_t status = scene_interpolate(&rig->scene, &test_control_view, frame.alpha);
        test_check(look == CONTROL_OK && status == SCENE_OK, "mouse frame presentation");
        float yaw = -(float)(i + 1) * 10 * CONTROL_TEST_TUNING.yaw_per_px;
        vec3_t expected = mat_forward(mat_rotate_y(yaw));
        test_check(test_near_vec(mat_forward(test_control_view.nodes[rig->node].world), expected),
                   "each mouse delta is visible in full on this frame");
        test_check(test_near(test_control_view.nodes[rig->node].position.x, frame.expected_x),
                   "look preserves position history");
        input_end_frame(&rig->input);
    }
    test_control_rig_deinit(rig);
}

static void test_control_pad(void)
{
    static const input_axis_bind_t axes[] = {
        { .action = CONTROL_TEST_FORWARD, .source = INPUT_SOURCE_PAD_FORWARD },
        { .action = CONTROL_TEST_LOOK_X, .source = INPUT_SOURCE_MOUSE_X },
        { .action = CONTROL_TEST_LOOK_X, .source = INPUT_SOURCE_PAD_RIGHT_X },
        { .action = CONTROL_TEST_LOOK_Y, .source = INPUT_SOURCE_PAD_RIGHT_Y }
    };
    input_map_t map = { .axes = axes, .axis_count = sizeof(axes) / sizeof(axes[0]) };
    control_rig_t rig = {0};
    size_t node = 0;
    if (!test_control_rig_init(&rig) ||
        !test_check(test_add_root(&rig.scene, &node, vec_zero()), "pad look node") ||
        !test_check(control_attach(&rig.control, node, NN_NONE, CONTROL_DRIVE_KINEMATIC)
                    == CONTROL_OK, "attach pad") ||
        !test_check(input_init(&rig.input, map) == INPUT_OK, "bind pad")) {
        test_control_rig_deinit(&rig);
        return;
    }
    rig.control.cfg.pad_look.yaw_rad_s = 2.0f;
    rig.control.cfg.pad_look.pitch_rad_s = 1.0f;
    test_control_pad_drive(&rig, node);
    test_control_pad_rate(&rig, node, 60);
    test_control_pad_rate(&rig, node, 120);
    test_check(control_look_frame(&rig.control, -1.0f, NULL) == CONTROL_ERR_ARG, "negative dt");
    test_check(control_look_frame(&rig.control, NAN, NULL) == CONTROL_ERR_ARG, "NaN dt");
    test_control_rig_deinit(&rig);
}

static void test_control_pad_drive(control_rig_t *rig, size_t node)
{
    vec3_t position = vec_zero();
    scene_update(&rig->scene);
    input_feed_pad_axis(&rig->input, INPUT_SOURCE_PAD_LEFT_Y, -1);
    test_check(control_drive(&rig->control, 1) == CONTROL_OK, "pad drive");
    test_check(scene_position(&rig->scene, &position, node) == SCENE_OK &&
               test_near(position.z, -CONTROL_TEST_TUNING.fly_mps), "pad forward follows -Z");
    input_clear_pad(&rig->input);
}

static void test_control_pad_rate(control_rig_t *rig, size_t node, size_t rate)
{
    vec3_t applied = vec_zero();
    test_check(scene_set_euler_immediate(&rig->scene, node, vec_zero()) == SCENE_OK, "reset");
    input_feed_pad_axis(&rig->input, INPUT_SOURCE_PAD_RIGHT_X, 0.5f);
    input_feed_pad_axis(&rig->input, INPUT_SOURCE_PAD_RIGHT_Y, -0.5f);
    input_feed_motion(&rig->input, (input_motion_t){ .delta_x = 10.0f });
    float dt = 1.0f / (float)rate;
    for (size_t frame = 0; frame < rate; frame++) {
        test_check(control_look_frame(&rig->control, dt, &applied) == CONTROL_OK, "look frame");
        input_end_frame(&rig->input);
    }
    test_check(fabsf(applied.x - 0.5f) < 0.00001f && fabsf(applied.y + 1.1f) < 0.00001f,
               "one second of stick plus one mouse delta");
}

static void test_control_free(void)
{
    control_rig_t *rig = &test_control_fixture;
    size_t free_node = 0;
    vec3_t euler = vec_zero();
    vec3_t position = vec_zero();

    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    if (test_check(test_add_root(&rig->scene, &free_node, vec_zero()), "free node")) {
        control_attach(&rig->control, free_node, NN_NONE, CONTROL_DRIVE_KINEMATIC);
        input_script_axis(&rig->input, CONTROL_TEST_LOOK_Y, -CONTROL_TEST_HUGE_PX);
        vec3_t applied = vec_zero();
        test_check(control_look_capture(&rig->control, &applied) == CONTROL_OK &&
                   applied.x == CONTROL_TEST_TUNING.pitch_limit_rad, "capture clamped pitch");
        scene_euler(&rig->scene, &euler, free_node);
        test_check(test_near(euler.x, CONTROL_TEST_TUNING.pitch_limit_rad), "pitch is clamped");
        scene_set_euler(&rig->scene, free_node, vec_zero());
        scene_update(&rig->scene);
        input_script_axis(&rig->input, CONTROL_TEST_FORWARD, 1.0f);
        test_check(control_drive(&rig->control, 1.0f) == CONTROL_OK, "free drive");
        scene_position(&rig->scene, &position, free_node);
        test_check(test_near_vec(position, vec_make(0.0f, 0.0f, -CONTROL_TEST_TUNING.fly_mps)),
                   "free flight follows -Z at fly speed");
    }
    test_control_rig_deinit(rig);
}

static void test_control_errors(void)
{
    control_rig_t *rig = &test_control_fixture;
    control_t fresh;
    control_cfg_t no_scene = { .scene = NULL };

    if (!test_control_rig_init(rig)) {
        test_control_rig_deinit(rig);
        return;
    }
    test_check(control_init(&fresh, no_scene) == CONTROL_ERR_ARG, "init without scene");
    test_check(control_init(&fresh, rig->control.cfg) == CONTROL_OK, "fresh init");
    test_check(control_look(&fresh) == CONTROL_ERR_ARG, "look unattached");
    test_check(control_drive(&fresh, CONTROL_TEST_STEP_S) == CONTROL_ERR_ARG, "drive unattached");
    test_check(control_attach(&fresh, rig->node, NN_NONE, CONTROL_DRIVE_PHYSICS)
               == CONTROL_ERR_ARG, "physics drive needs a body");
    test_check(control_drive(&rig->control, -1.0f) == CONTROL_ERR_ARG, "negative dt");
    test_check(control_latch(NULL) == CONTROL_ERR_ARG, "latch null");
    test_control_rig_deinit(rig);
}

static void test_control_replaced(void)
{
    control_rig_t *rig = &test_control_fixture;
    if (test_control_rig_init(rig)) {
        physics_desc_t desc = { .node = rig->node };
        test_check(physics_remove(&rig->physics, rig->body) == PHYSICS_OK &&
                   physics_add(&rig->physics, &rig->body, desc) == PHYSICS_OK,
                   "replace driven body");
        test_check(control_drive(&rig->control, CONTROL_TEST_STEP_S) == CONTROL_ERR_PHYSICS,
                   "controller rejects replacement body");
        test_check(scene_remove(&rig->scene, rig->node) == SCENE_OK &&
                   scene_add(&rig->scene, &rig->node, NN_NONE) == SCENE_OK, "replace driven node");
        test_check(control_look(&rig->control) == CONTROL_ERR_SCENE,
                   "controller rejects replacement node");
    }
    test_control_rig_deinit(rig);
}

static void test_control_replay(const char *dir)
{
    control_rig_t *rig = &test_control_fixture;
    control_test_recording_t take = {0};
    replay_config_t cfg = { .step_s = CONTROL_TEST_STEP_S, .actions = CONTROL_TEST_ACTIONS };
    char path[PATH_BYTES];
    if (!test_check(test_path(path, dir, "controller-live.nnrp") &&
                    replay_init(&take.replay, take.storage, CONTROL_TEST_LIVE_STEPS, cfg)
                    == REPLAY_OK, "live replay setup"))
        return;
    bool recorded = test_control_rig_init(rig) && test_control_record(rig, &take);
    test_control_rig_deinit(rig);
    if (!test_check(recorded && replay_save(&take.replay, path) == REPLAY_OK &&
                    replay_load(&take.replay, path) == REPLAY_OK, "save and reload live recording"))
        return;
    bool matched = take.replay.count == CONTROL_TEST_LIVE_STEPS && test_control_rig_init(rig) &&
                   test_control_play(rig, &take);
    test_check(matched, "live controller and playback match every tick");
    test_control_rig_deinit(rig);
}

static bool test_control_record(control_rig_t *rig, control_test_recording_t *take)
{
    static const input_axis_bind_t axes[] = {
        { .action = CONTROL_TEST_FORWARD, .source = INPUT_SOURCE_KEYS, .positive = INPUT_KEY_W },
        { .action = CONTROL_TEST_LOOK_X, .source = INPUT_SOURCE_MOUSE_X }
    };
    static const input_edge_bind_t jump = { .action = CONTROL_TEST_JUMP, .key = INPUT_KEY_SPACE };
    static const control_test_frame_t frames[] = {
        {17, true, 0}, {0, false, 2}, {-9, false, 1}, {0, false, 1}
    };
    input_map_t map = { .axes = axes, .axis_count = sizeof(axes) / sizeof(axes[0]),
                        .edges = &jump, .edge_count = 1 };
    if (input_init(&rig->input, map) != INPUT_OK)
        return false;
    input_feed_key(&rig->input, INPUT_KEY_W, true);
    for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); i++) {
        if (!test_control_record_frame(rig, take, frames[i]))
            return false;
    }
    const replay_step_t *steps = take->storage;
    return take->replay.count == CONTROL_TEST_LIVE_STEPS && steps[0].look.yaw_rad < 0 &&
           steps[0].look.yaw_rad == steps[1].look.yaw_rad &&
           steps[2].look.yaw_rad > steps[1].look.yaw_rad && steps[0].pressed != 0 &&
           steps[1].pressed == 0 && rig->physics.bodies[rig->body].velocity_mps.y > 0;
}

static bool test_control_record_frame(control_rig_t *rig, control_test_recording_t *take,
                                      control_test_frame_t frame)
{
    input_feed_motion(&rig->input, (input_motion_t){ .delta_x = frame.mouse_x });
    input_feed_key(&rig->input, INPUT_KEY_SPACE, frame.jump);
    if (control_look_capture(&rig->control, &take->angles) != CONTROL_OK ||
        control_latch(&rig->control) != CONTROL_OK ||
        replay_latch(&take->replay, &rig->input) != REPLAY_OK)
        return false;
    replay_look_t look = { .yaw_rad = take->angles.y, .pitch_rad = take->angles.x };
    for (size_t i = 0; i < frame.steps; i++) {
        size_t tick = take->replay.count;
        if (replay_record(&take->replay, &rig->input, look) != REPLAY_OK ||
            !test_control_step(rig, 1) ||
            replay_hash(&rig->physics, &take->hashes[tick]) != REPLAY_OK)
            return false;
    }
    input_end_frame(&rig->input);
    return true;
}

static bool test_control_play(control_rig_t *rig, const control_test_recording_t *take)
{
    for (size_t i = 0; i < take->replay.count; i++) {
        replay_look_t look = {0};
        uint64_t hash = 0;
        if (replay_apply(&take->replay, &rig->input, &look, i) != REPLAY_OK)
            return false;
        vec3_t euler = vec_make(look.pitch_rad, look.yaw_rad, 0);
        if (scene_set_euler_immediate(&rig->scene, rig->node, euler) != SCENE_OK ||
            control_latch(&rig->control) != CONTROL_OK || !test_control_step(rig, 1) ||
            replay_hash(&rig->physics, &hash) != REPLAY_OK || hash != take->hashes[i])
            return false;
        input_end_frame(&rig->input);
    }
    return true;
}
