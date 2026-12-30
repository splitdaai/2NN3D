/* test_flight.c: flight on the fixed step, from mapped input to the travelled line. */

#include <float.h>
#include <math.h>
#include <stddef.h>

#include "nn3d/flight.h"
#include "test.h"

enum {
    FLIGHT_TEST_TURN, FLIGHT_TEST_TILT, FLIGHT_TEST_LIFT, FLIGHT_TEST_THROTTLE,
    FLIGHT_TEST_BRAKE, FLIGHT_TEST_BOOST, FLIGHT_TEST_LOOK_X, FLIGHT_TEST_LOOK_Y
};
enum { FLIGHT_TEST_HZ = 60, FLIGHT_TEST_REPLAY_STEPS = 1200 };
static const float FLIGHT_TEST_STEP_S = 1.0f / (float)FLIGHT_TEST_HZ;
static const float FLIGHT_TEST_EPS = 1e-4f;
static const float FLIGHT_TEST_QUARTER_RAD = 1.57079632679f;

/* Key and mouse bindings that a flying game might choose. */
static const input_axis_bind_t FLIGHT_TEST_AXES[] = {
    {FLIGHT_TEST_TURN, INPUT_SOURCE_KEYS, INPUT_KEY_A, INPUT_KEY_D},
    {FLIGHT_TEST_TILT, INPUT_SOURCE_KEYS, INPUT_KEY_UP, INPUT_KEY_DOWN},
    {FLIGHT_TEST_LIFT, INPUT_SOURCE_KEYS, INPUT_KEY_SPACE, INPUT_KEY_Q},
    {FLIGHT_TEST_THROTTLE, INPUT_SOURCE_KEYS, INPUT_KEY_W, INPUT_KEY_S},
    {FLIGHT_TEST_BRAKE, INPUT_SOURCE_PAD_LEFT_TRIGGER, INPUT_KEY_NONE, INPUT_KEY_NONE},
    {FLIGHT_TEST_BOOST, INPUT_SOURCE_KEYS, INPUT_KEY_LSHIFT, INPUT_KEY_NONE},
    {FLIGHT_TEST_LOOK_X, INPUT_SOURCE_MOUSE_X, INPUT_KEY_NONE, INPUT_KEY_NONE},
    {FLIGHT_TEST_LOOK_X, INPUT_SOURCE_PAD_RIGHT_X, INPUT_KEY_NONE, INPUT_KEY_NONE},
    {FLIGHT_TEST_LOOK_Y, INPUT_SOURCE_MOUSE_Y, INPUT_KEY_NONE, INPUT_KEY_NONE}
};
static const input_edge_bind_t FLIGHT_TEST_EDGES[] = {{FLIGHT_TEST_BOOST, INPUT_KEY_LSHIFT}};

/* The rates used by most checks, with an open sky. */
static flight_cfg_t test_flight_cfg(void);

/* A controller at its starting pose. */
static flight_t test_flight_make(void);

/* Devices at rest with the test bindings. */
static input_t test_flight_devices(void);

/* Latch one command and hold it for a number of fixed steps. */
static void test_flight_hold(flight_t *flight, flight_command_t command, size_t steps);

/* Compare commands field by field, ignoring struct padding. */
static bool test_flight_same_command(flight_command_t a, flight_command_t b);

/* Compare every moving field exactly. NaN never matches. */
static bool test_flight_is_same(const flight_t *a, const flight_t *b);

/* One changed configuration must fail and leave the controller alone. */
static void test_flight_refuses(flight_cfg_t cfg, const char *name);

/* Check refused settings and starting poses. */
static void test_flight_cfgs(void);

/* Check NULL arguments, invalid commands and invalid time. */
static void test_flight_args(void);

/* Reject overflow without consuming a command. Tiny rates still allow level flight. */
static void test_flight_limits(void);

/* Left turns raise yaw, bank left and fly toward -X. The bank levels out afterward. */
static void test_flight_turns(void);

/* Tilt and look both stop at the pitch limit, and a climb gains height. */
static void test_flight_pitch(void);

/* Vertical thrust works at any speed and settles when released. */
static void test_flight_lift(void);

/* Check thrust, boost, release, coasting and braking. */
static void test_flight_throttle(void);

/* Braking spends only part of the step that crosses zero. Forward thrust also crosses it. */
static void test_flight_zero(void);

/* Keys, triggers, mouse and stick reach the command with the right signs. */
static void test_flight_input(void);

/* A tap between steps lasts for one step. Later turns take precedence. */
static void test_flight_edges(void);

/* A boost press and release in the same frame drives exactly one step. */
static void test_flight_boost(void);

/* A frame's look is applied once, however many steps or frames share it. */
static void test_flight_look(void);

/* Unconsumed look affects presentation only. Cancelling retains motion. */
static void test_flight_preview(void);

/* Keep the preview through the consuming step while turn and bank still interpolate. */
static void test_flight_present(void);

/* A steady mouse turn gives the same roll with one, two or four steps per frame. */
static void test_flight_bank(void);

/* The craft rebounds inside its volume and the reported lines stay connected. */
static void test_flight_bounds(void);

/* Reset restores the start and drops waiting input. */
static void test_flight_resets(void);

/* A repeatable command with long and short presses for one replay step. */
static flight_command_t test_flight_script(size_t step);

/* The same commands from the start or from a checkpoint repeat every bit. */
static void test_flight_replay(void);

void test_flight_run(void)
{
    test_flight_cfgs();
    test_flight_args();
    test_flight_limits();
    test_flight_turns();
    test_flight_pitch();
    test_flight_lift();
    test_flight_throttle();
    test_flight_zero();
    test_flight_input();
    test_flight_edges();
    test_flight_boost();
    test_flight_look();
    test_flight_preview();
    test_flight_present();
    test_flight_bank();
    test_flight_bounds();
    test_flight_resets();
    test_flight_replay();
}

static flight_cfg_t test_flight_cfg(void)
{
    return (flight_cfg_t){
        .actions = {
            .turn = FLIGHT_TEST_TURN, .tilt = FLIGHT_TEST_TILT, .lift = FLIGHT_TEST_LIFT,
            .throttle = FLIGHT_TEST_THROTTLE, .brake = FLIGHT_TEST_BRAKE,
            .boost = FLIGHT_TEST_BOOST, .look_x = FLIGHT_TEST_LOOK_X,
            .look_y = FLIGHT_TEST_LOOK_Y
        },
        .tuning = {
            .yaw_rad_s = 1.5f, .pitch_rad_s = 1, .pitch_limit_rad = 1,
            .look_yaw_per_px = 0.004f, .look_pitch_per_px = 0.002f,
            .look_yaw_rad_s = 2, .look_pitch_rad_s = 1,
            .bank_rad = 0.6f, .bank_s = 0.06f, .look_bank_rad_s = 1.6f,
            .lift_mps = 19, .lift_mps2 = 95, .cruise_mps = 44, .boost_mps = 100,
            .reverse_mps = 17, .drive_mps2 = 52, .boost_mps2 = 98, .brake_mps2 = 108,
            .reverse_mps2 = 35, .coast_mps2 = 12, .coast_per_s = 0.5f
        },
        .start = {.motion = {.position = {.y = 60}}}
    };
}

static flight_t test_flight_make(void)
{
    flight_cfg_t cfg = test_flight_cfg();
    flight_t flight = {0};
    test_check(flight_init(&flight, &cfg) == FLIGHT_OK, "flight starts");
    return flight;
}

static input_t test_flight_devices(void)
{
    input_map_t map = {
        .axes = FLIGHT_TEST_AXES,
        .axis_count = sizeof(FLIGHT_TEST_AXES) / sizeof(FLIGHT_TEST_AXES[0]),
        .edges = FLIGHT_TEST_EDGES, .edge_count = 1
    };
    input_t input;
    test_check(input_init(&input, map) == INPUT_OK, "flight bindings load");
    return input;
}

static void test_flight_hold(flight_t *flight, flight_command_t command, size_t steps)
{
    bool stepped = flight_latch(flight, &command) == FLIGHT_OK;
    for (size_t i = 0; i < steps; i++)
        stepped = flight_step(flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK && stepped;
    test_check(stepped, "flight holds a command");
}

static bool test_flight_same_command(flight_command_t a, flight_command_t b)
{
    return a.turn == b.turn && a.tilt == b.tilt && a.lift == b.lift &&
           a.throttle == b.throttle && a.brake == b.brake && a.boost == b.boost &&
           a.boost_pressed == b.boost_pressed && a.frame_s == b.frame_s &&
           a.look_yaw_rad == b.look_yaw_rad && a.look_pitch_rad == b.look_pitch_rad;
}

static bool test_flight_is_same(const flight_t *a, const flight_t *b)
{
    const physics_kinematic_t *m = &a->state.motion;
    const physics_kinematic_t *n = &b->state.motion;
    return vec_near(m->position, n->position, 0) && m->yaw_rad == n->yaw_rad &&
           m->pitch_rad == n->pitch_rad && m->speed_mps == n->speed_mps &&
           m->vertical_mps == n->vertical_mps && a->state.roll_rad == b->state.roll_rad &&
           a->pending == b->pending && a->look_yaw_rad_s == b->look_yaw_rad_s &&
           test_flight_same_command(a->command, b->command) &&
           test_flight_same_command(a->held, b->held);
}

static void test_flight_refuses(flight_cfg_t cfg, const char *name)
{
    flight_t flight = test_flight_make();
    test_flight_hold(&flight, (flight_command_t){.throttle = 1, .turn = 1}, 3);
    flight_t before = flight;
    test_check(flight_init(&flight, &cfg) == FLIGHT_ERR_ARG, name);
    test_check(test_flight_is_same(&flight, &before), "refused settings change nothing");
}

static void test_flight_cfgs(void)
{
    flight_cfg_t cfg = test_flight_cfg();
    cfg.actions.boost = INPUT_MAX_ACTIONS;
    test_flight_refuses(cfg, "flight actions stay in range");
    cfg = test_flight_cfg();
    cfg.tuning.cruise_mps = -1;
    test_flight_refuses(cfg, "flight rates are not negative");
    cfg = test_flight_cfg();
    cfg.tuning.coast_per_s = NAN;
    test_flight_refuses(cfg, "flight rates are finite");
    cfg = test_flight_cfg();
    cfg.tuning.pitch_limit_rad = 1.6f;
    test_flight_refuses(cfg, "flight never pitches past vertical");
    cfg = test_flight_cfg();
    cfg.start.motion.pitch_rad = -1.2f;
    test_flight_refuses(cfg, "flight starts within its pitch limit");
    cfg = test_flight_cfg();
    cfg.start.motion.position.x = INFINITY;
    test_flight_refuses(cfg, "flight starts at a finite point");
    cfg = test_flight_cfg();
    cfg.start.motion.speed_mps = NAN;
    test_flight_refuses(cfg, "flight starts at a finite speed");
    cfg = test_flight_cfg();
    cfg.bounded = true;
    cfg.volume = (physics_volume_t){.horizontal = {-9, 9, -9, 9}, .min_y = 8, .max_y = 50};
    test_flight_refuses(cfg, "flight starts inside its volume");
    cfg.volume.max_y = 90;
    cfg.volume.restitution = 2;
    test_flight_refuses(cfg, "flight needs a valid volume");
}

static void test_flight_args(void)
{
    flight_cfg_t cfg = test_flight_cfg();
    flight_t flight = test_flight_make();
    flight_t before = flight;
    flight_command_t command = {.turn = 1.5f};
    test_check(flight_init(NULL, &cfg) == FLIGHT_ERR_ARG &&
               flight_init(&flight, NULL) == FLIGHT_ERR_ARG, "flight needs its arguments");
    test_check(flight_latch(NULL, &command) == FLIGHT_ERR_ARG &&
               flight_latch(&flight, NULL) == FLIGHT_ERR_ARG, "latch needs its arguments");
    test_check(flight_latch(&flight, &command) == FLIGHT_ERR_ARG, "turn stays within full input");
    command = (flight_command_t){.brake = -0.5f};
    test_check(flight_latch(&flight, &command) == FLIGHT_ERR_ARG, "brake is not negative");
    command = (flight_command_t){.look_yaw_rad = NAN};
    test_check(flight_latch(&flight, &command) == FLIGHT_ERR_ARG, "look is finite");
    command = (flight_command_t){.frame_s = -1};
    test_check(flight_latch(&flight, &command) == FLIGHT_ERR_ARG, "frames need valid time");
    test_check(flight_step(NULL, NULL, 1) == FLIGHT_ERR_ARG &&
               flight_step(&flight, NULL, -1) == FLIGHT_ERR_ARG &&
               flight_step(&flight, NULL, NAN) == FLIGHT_ERR_ARG, "step needs valid time");
    test_check(test_flight_is_same(&flight, &before), "refused input changes nothing");
    flight_reset(NULL);

    command = (flight_command_t){.throttle = 1, .look_yaw_rad = 0.5f};
    test_check(flight_latch(&flight, &command) == FLIGHT_OK, "flight accepts a command");
    vec3_t angles = {0};
    flight_look_t look = flight_snapshot_look(&flight);
    test_check(!flight_present_look(&flight, &angles, look, NAN) &&
               !flight_present_look(NULL, &angles, look, 0) &&
               !flight_present_look(&flight, NULL, look, 0) &&
               angles.y == 0, "invalid preview leaves the pose alone");
    before = flight;
    flight_path_t path = {0};
    test_check(flight_step(&flight, &path, 0) == FLIGHT_OK &&
               test_flight_is_same(&flight, &before), "no time keeps the waiting input");
    test_check(vec_near(path.from, path.to, 0), "no time covers no distance");
    test_check(flight_step(&flight, NULL, FLT_MAX) == FLIGHT_ERR_ARG &&
               test_flight_is_same(&flight, &before), "overflow keeps the waiting input");
}

static void test_flight_limits(void)
{
    static const flight_command_t large[] = {
        {.look_yaw_rad = FLT_MAX}, {.look_pitch_rad = FLT_MAX}, {.frame_s = FLT_MAX}
    };
    flight_t flight = test_flight_make();
    for (size_t i = 0; i < sizeof(large) / sizeof(large[0]); ++i) {
        flight_reset(&flight);
        test_check(flight_latch(&flight, &large[i]) == FLIGHT_OK, "large finite input fits");
        flight_t before = flight;
        flight_command_t next = large[i];
        next.turn = 1;
        test_check(flight_latch(&flight, &next) == FLIGHT_ERR_ARG &&
                   test_flight_is_same(&flight, &before), "a refused merge changes nothing");
        test_check(flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK,
                   "the original input can still step");
    }
    flight_cfg_t cfg = test_flight_cfg();
    cfg.tuning.look_bank_rad_s = FLT_TRUE_MIN;
    test_check(flight_init(&flight, &cfg) == FLIGHT_OK &&
               flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               flight.state.roll_rad == 0, "tiny bank rates keep idle flight level");
}

static void test_flight_turns(void)
{
    flight_t flight = test_flight_make();
    test_flight_hold(&flight, (flight_command_t){.turn = 1, .throttle = 1}, FLIGHT_TEST_HZ);
    physics_kinematic_t motion = flight.state.motion;
    test_check(test_near(motion.yaw_rad, 1.5f), "a left turn raises yaw");
    test_check(motion.position.x < -1, "a left turn flies toward -X");
    test_check(test_near(flight.state.roll_rad, 0.6f), "a left turn banks left");
    vec3_t velocity = flight_velocity(&flight.state);
    vec3_t nose = mat_forward(quat_matrix(flight_rotation(&flight.state)));
    test_check(vec_near(velocity, vec_scale(nose, motion.speed_mps), 1e-3f),
               "the craft flies along its nose");
    test_flight_hold(&flight, (flight_command_t){0}, FLIGHT_TEST_HZ);
    test_check(fabsf(flight.state.roll_rad) < FLIGHT_TEST_EPS, "the bank levels after a turn");
    test_flight_hold(&flight, (flight_command_t){.turn = -1}, 4 * FLIGHT_TEST_HZ);
    test_check(test_near(flight.state.roll_rad, -0.6f), "a right turn banks right");
    test_check(test_near(flight.state.motion.yaw_rad, 1.5f - 6 + 6.2831853f), "yaw wraps");
}

static void test_flight_pitch(void)
{
    flight_t flight = test_flight_make();
    test_flight_hold(&flight, (flight_command_t){.tilt = 1, .throttle = 1}, 2 * FLIGHT_TEST_HZ);
    test_check(flight.state.motion.pitch_rad == 1, "climbing stops at the pitch limit");
    test_check(flight.state.motion.position.y > 70, "a raised nose climbs");
    test_flight_hold(&flight, (flight_command_t){.look_pitch_rad = -9}, 1);
    test_check(flight.state.motion.pitch_rad == -1, "looking stops at the pitch limit");
    test_flight_hold(&flight, (flight_command_t){.tilt = 0.5f}, 1);
    test_check(flight.state.motion.pitch_rad > -1, "the nose leaves its limit at once");
}

static void test_flight_lift(void)
{
    flight_t flight = test_flight_make();
    test_flight_hold(&flight, (flight_command_t){.lift = 1}, 1);
    test_check(test_near(flight.state.motion.vertical_mps, 95 * FLIGHT_TEST_STEP_S),
               "lift accelerates for one step");
    test_flight_hold(&flight, (flight_command_t){.lift = 1}, FLIGHT_TEST_HZ);
    test_check(flight.state.motion.vertical_mps == 19, "lift reaches its limit");
    test_check(flight.state.motion.position.y > 70 && flight.state.motion.position.z == 0,
               "lift climbs without moving forward");
    test_flight_hold(&flight, (flight_command_t){0}, FLIGHT_TEST_HZ);
    test_check(flight.state.motion.vertical_mps == 0, "released lift settles");
    test_flight_hold(&flight, (flight_command_t){.lift = -0.5f}, FLIGHT_TEST_HZ);
    test_check(flight.state.motion.vertical_mps == -9.5f, "partial lift descends");
}

static void test_flight_throttle(void)
{
    flight_t flight = test_flight_make();
    const physics_kinematic_t *motion = &flight.state.motion;
    test_flight_hold(&flight, (flight_command_t){.throttle = 1}, 1);
    test_check(test_near(motion->speed_mps, 52 * FLIGHT_TEST_STEP_S), "thrust sets acceleration");
    test_flight_hold(&flight, (flight_command_t){.throttle = 0.5f}, 2 * FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == 22, "half thrust cruises at half speed");
    test_flight_hold(&flight, (flight_command_t){.boost = true}, 2 * FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == 100, "boost needs no throttle");
    test_flight_hold(&flight, (flight_command_t){.throttle = 1}, 2 * FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == 44, "released boost returns to cruise");
    test_flight_hold(&flight, (flight_command_t){0}, 1);
    test_check(test_near(motion->speed_mps, 44 - 34 * FLIGHT_TEST_STEP_S), "coasting slows");
    test_flight_hold(&flight, (flight_command_t){0}, 4 * FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == 0, "coasting stops");

    test_flight_hold(&flight, (flight_command_t){.throttle = 1}, FLIGHT_TEST_HZ);
    flight_command_t all = {.throttle = 1, .brake = 1, .boost = true};
    test_flight_hold(&flight, all, FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == 0, "the brake wins and holds still");
    flight_command_t back = {.throttle = -1, .boost = true};
    test_flight_hold(&flight, back, FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == -17, "reverse wins over boost");
    test_check(flight_velocity(&flight.state).z == 17, "reverse flies backward");
    test_flight_hold(&flight, (flight_command_t){.throttle = -0.5f}, FLIGHT_TEST_HZ);
    test_check(motion->speed_mps == -8.5f, "half reverse reaches half speed");
}

static void test_flight_zero(void)
{
    flight_cfg_t cfg = test_flight_cfg();
    cfg.start.motion.speed_mps = 0.9f;
    flight_t flight = {0};
    test_check(flight_init(&flight, &cfg) == FLIGHT_OK, "flight starts at speed");
    /* 0.9 m/s takes half of this step at 108 m/s^2. The other half reverses at 35. */
    test_flight_hold(&flight, (flight_command_t){.throttle = -1}, 1);
    test_check(fabsf(flight.state.motion.speed_mps + 35 * FLIGHT_TEST_STEP_S * 0.5f) <
               FLIGHT_TEST_EPS, "reversing splits the step at zero");
    flight_reset(&flight);
    test_flight_hold(&flight, (flight_command_t){.brake = 1}, 1);
    test_check(flight.state.motion.speed_mps == 0, "braking stops at zero");
    flight_reset(&flight);
    test_flight_hold(&flight, (flight_command_t){.throttle = -1}, FLIGHT_TEST_HZ);
    bool rising = true;
    float last_mps = flight.state.motion.speed_mps;
    for (size_t i = 0; i < FLIGHT_TEST_HZ; i++) {
        test_flight_hold(&flight, (flight_command_t){.throttle = 1}, 1);
        rising = flight.state.motion.speed_mps > last_mps && rising;
        last_mps = flight.state.motion.speed_mps;
    }
    test_check(rising && last_mps > 30, "forward thrust passes zero without stalling");
}

static void test_flight_input(void)
{
    input_t input = test_flight_devices();
    flight_t flight = test_flight_make();
    input_feed_key(&input, INPUT_KEY_A, true);
    input_feed_key(&input, INPUT_KEY_UP, true);
    input_feed_key(&input, INPUT_KEY_Q, true);
    input_feed_key(&input, INPUT_KEY_S, true);
    input_feed_pad_axis(&input, INPUT_SOURCE_PAD_LEFT_TRIGGER, 0.5f);
    input_feed_motion(&input, (input_motion_t){.delta_x = 10, .delta_y = -20});
    flight_command_t command = flight_read(&flight, &input, FLIGHT_TEST_STEP_S);
    test_check(command.turn == 1 && command.tilt == 1 && command.lift == -1 &&
               command.throttle == -1 && command.brake == 0.5f && !command.boost,
               "keys and trigger reach the command");
    test_check(fabsf(command.look_yaw_rad + 0.04f) < FLIGHT_TEST_EPS &&
               fabsf(command.look_pitch_rad - 0.04f) < FLIGHT_TEST_EPS,
               "the mouse looks right and up");
    test_check(flight_latch(&flight, &command) == FLIGHT_OK, "mapped input is in range");

    input_end_frame(&input);
    input_feed_pad_axis(&input, INPUT_SOURCE_PAD_RIGHT_X, 1);
    command = flight_read(&flight, &input, 0.5f);
    test_check(fabsf(command.look_yaw_rad + 1) < FLIGHT_TEST_EPS, "the stick looks over time");
    command = flight_read(&flight, &input, NAN);
    test_check(command.turn == 0 && command.look_yaw_rad == 0, "invalid time reads as idle");
    command = flight_read(&flight, NULL, 0);
    test_check(command.throttle == 0, "no input reads as idle");
}

static void test_flight_edges(void)
{
    flight_t flight = test_flight_make();
    flight_command_t idle = {0};
    flight_command_t tap = {
        .turn = 1, .lift = 1, .throttle = 1, .tilt = 1, .look_pitch_rad = 0.2f
    };
    test_check(flight_latch(&flight, &tap) == FLIGHT_OK &&
               flight_latch(&flight, &idle) == FLIGHT_OK, "two frames share a step");
    test_check(flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK, "the tap steps");
    float yaw = flight.state.motion.yaw_rad;
    float speed_mps = flight.state.motion.speed_mps;
    test_check(yaw > 0 && speed_mps > 0 && flight.state.motion.vertical_mps > 0,
               "a tap between steps still counts");
    test_check(fabsf(flight.state.motion.pitch_rad - (0.2f + FLIGHT_TEST_STEP_S)) < FLIGHT_TEST_EPS,
               "tilt and pitch both survive the idle frame");
    test_check(flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK, "the release steps");
    test_check(flight.state.motion.yaw_rad == yaw && flight.state.motion.speed_mps < speed_mps,
               "a tap lasts for one step");

    flight_reset(&flight);
    test_flight_hold(&flight, (flight_command_t){.turn = 1, .boost = true}, 0);
    test_flight_hold(&flight, (flight_command_t){.turn = -1}, 1);
    test_check(flight.state.motion.yaw_rad < 0, "the later nonzero turn wins");
    test_check(test_near(flight.state.motion.speed_mps, 98 * FLIGHT_TEST_STEP_S),
               "a waiting boost survives release");
    test_flight_hold(&flight, (flight_command_t){.throttle = 1}, FLIGHT_TEST_HZ);
    test_flight_hold(&flight, (flight_command_t){.brake = 0.5f}, 0);
    test_flight_hold(&flight, idle, 1);
    test_check(test_near(flight.state.motion.speed_mps, 44 - 54 * FLIGHT_TEST_STEP_S),
               "a waiting half brake slows by half the rate");
}

static void test_flight_boost(void)
{
    static const size_t steps[] = {0, 1, 4};
    flight_cfg_t cfg = test_flight_cfg();
    /* With no drag the final speed counts exactly how many steps boosted. */
    cfg.tuning.coast_mps2 = 0;
    cfg.tuning.coast_per_s = 0;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        flight_t flight = {0};
        test_check(flight_init(&flight, &cfg) == FLIGHT_OK, "boost test starts");
        input_t input = test_flight_devices();
        input_feed_key(&input, INPUT_KEY_LSHIFT, true);
        input_feed_key(&input, INPUT_KEY_LSHIFT, false);
        float frame_s = (float)steps[i] * FLIGHT_TEST_STEP_S;
        test_flight_hold(&flight, flight_read(&flight, &input, frame_s), steps[i]);
        input_end_frame(&input);
        test_flight_hold(&flight, flight_read(&flight, &input, FLIGHT_TEST_STEP_S), 1);
        test_check(test_near(flight.state.motion.speed_mps, 98 * FLIGHT_TEST_STEP_S),
                   "a tap boosts once regardless of steps per frame");
        flight_reset(&flight);
        input_feed_key(&input, INPUT_KEY_LSHIFT, true);
        test_flight_hold(&flight, flight_read(&flight, &input, 4 * FLIGHT_TEST_STEP_S), 4);
        test_check(test_near(flight.state.motion.speed_mps, 4 * 98 * FLIGHT_TEST_STEP_S),
                   "held boost drives every step");
    }
}

static void test_flight_look(void)
{
    static const flight_command_t look = {.look_yaw_rad = 0.3f, .look_pitch_rad = 0.2f};
    flight_t once = test_flight_make();
    test_flight_hold(&once, look, 1);
    test_check(once.state.roll_rad > 0, "looking left banks left");
    float yaw = once.state.motion.yaw_rad;
    test_flight_hold(&once, (flight_command_t){0}, 1);
    test_check(once.state.motion.yaw_rad == yaw, "an idle frame does not repeat the look");

    flight_t slow = test_flight_make();
    test_flight_hold(&slow, look, 4);
    test_check(slow.state.motion.yaw_rad == 0.3f && slow.state.motion.pitch_rad == 0.2f,
               "a slow frame looks once across its steps");
    flight_t fast = test_flight_make();
    flight_command_t third = {.look_yaw_rad = 0.1f};
    for (size_t i = 0; i < 3; i++)
        test_check(flight_latch(&fast, &third) == FLIGHT_OK, "a fast frame latches its look");
    test_check(flight_step(&fast, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               fabsf(fast.state.motion.yaw_rad - 0.3f) < FLIGHT_TEST_EPS,
               "frames without a step add up their look");

    flight_cfg_t cfg = test_flight_cfg();
    cfg.tuning.look_bank_rad_s = 0;
    test_check(flight_init(&once, &cfg) == FLIGHT_OK, "look banking is optional");
    test_flight_hold(&once, look, 1);
    test_check(once.state.roll_rad == 0, "looking can keep the wings level");
}

static void test_flight_preview(void)
{
    flight_t flight = test_flight_make();
    test_flight_hold(&flight, (flight_command_t){.throttle = 1}, 5);
    flight_t idle = test_flight_make();
    idle.state = flight.state;
    flight_command_t command = {.look_yaw_rad = 0.3f, .look_pitch_rad = 2, .boost_pressed = true};
    test_check(flight_latch(&flight, &command) == FLIGHT_OK, "latch preview");
    flight_t before = flight;
    vec3_t pose = {0, 0, 0.1f};
    test_check(flight_preview_look(&flight, &pose) &&
               vec_near(pose, vec_make(1, 0.3f, 0.1f), FLIGHT_TEST_EPS) &&
               test_flight_is_same(&flight, &before), "preview clamps without consuming look");
    test_check(flight_step(&before, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               !flight_preview_look(&before, &pose) &&
               before.state.motion.pitch_rad == pose.x && before.state.motion.yaw_rad == pose.y,
               "step consumes the full look exactly once");
    flight_cancel_input(&flight);
    test_check(test_flight_is_same(&flight, &idle) &&
               flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               flight_step(&idle, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               test_flight_is_same(&flight, &idle), "interruption cancels pending boost and look");
}

static void test_flight_present(void)
{
    flight_t flight = test_flight_make();
    test_flight_hold(&flight, (flight_command_t){.turn = 1, .tilt = 1}, 2);
    flight_command_t drag = {.look_yaw_rad = 0.3f, .look_pitch_rad = 0.2f, .turn = 1};
    flight_look_t look = flight_snapshot_look(&flight);
    vec3_t pose = quat_euler(flight_rotation(&flight.state));
    vec3_t expected = vec_add(pose, vec_make(0.2f, 0.3f, 0));
    test_check(flight_latch(&flight, &drag) == FLIGHT_OK &&
               flight_present_look(&flight, &pose, look, 0.5f) &&
               vec_near(pose, expected, FLIGHT_TEST_EPS),
               "look is visible before any step");
    look = flight_snapshot_look(&flight);
    vec3_t start = {0};
    test_check(flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               flight_present_look(&flight, &start, look, 0) &&
               vec_near(start, pose, FLIGHT_TEST_EPS), "consuming look keeps the preview");
    vec3_t middle = {0};
    test_check(flight_present_look(&flight, &middle, look, 0.5f) &&
               middle.y > start.y && middle.y < flight.state.motion.yaw_rad &&
               middle.z > start.z && middle.z < flight.state.roll_rad,
               "turn and bank interpolate from the preview");
    test_check(flight_latch(&flight, &(flight_command_t){.look_yaw_rad = -0.1f}) == FLIGHT_OK,
               "a later frame adds a new drag");
    flight_t before = flight;
    vec3_t next = {0};
    test_check(flight_present_look(&flight, &next, look, 0.5f) &&
               vec_near(next, vec_make(middle.x, middle.y - 0.1f, middle.z), FLIGHT_TEST_EPS) &&
               test_flight_is_same(&flight, &before), "new look applies once on top of the blend");
    flight_cancel_input(&flight);
    look = flight_snapshot_look(&flight);
    test_check(flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               !flight_present_look(&flight, &next, look, 0.5f) &&
               vec_near(next, vec_make(middle.x, middle.y - 0.1f, middle.z), FLIGHT_TEST_EPS),
               "a step without look leaves the scene interpolation alone");
}

static void test_flight_bank(void)
{
    enum { HZ = 120 };
    static const size_t steps[] = {1, 2, 4};
    static const float rates[] = {0.8f, 1.6f};
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        for (size_t j = 0; j < sizeof(rates) / sizeof(rates[0]); ++j) {
            flight_t flight = test_flight_make();
            input_t input = test_flight_devices();
            float frame_s = (float)steps[i] / (float)HZ;
            float dx = -rates[j] * frame_s / flight.cfg.tuning.look_yaw_per_px;
            for (size_t tick = 0; tick < HZ; ++tick) {
                if (tick % steps[i] == 0) {
                    input_feed_motion(&input, (input_motion_t){.delta_x = dx});
                    flight_command_t look = flight_read(&flight, &input, frame_s);
                    test_check(flight_latch(&flight, &look) == FLIGHT_OK, "mouse look latches");
                    input_end_frame(&input);
                }
                test_check(flight_step(&flight, NULL, 1.0f / (float)HZ) == FLIGHT_OK, "bank steps");
            }
            test_check(fabsf(flight.state.motion.yaw_rad - rates[j]) < FLIGHT_TEST_EPS,
                       "each frame's mouse angle turns once");
            float expected = 0.6f * rates[j] / 1.6f;
            test_check(fabsf(flight.state.roll_rad - expected) < FLIGHT_TEST_EPS,
                       "steady look banks at its rate across all steps");
        }
    }
}

static void test_flight_bounds(void)
{
    flight_cfg_t cfg = test_flight_cfg();
    cfg.bounded = true;
    cfg.volume = (physics_volume_t){
        .horizontal = {-20, 20, -20, 20}, .min_y = 40, .max_y = 80, .restitution = 0.4f
    };
    cfg.start.motion.yaw_rad = 0.5f * FLIGHT_TEST_QUARTER_RAD;
    flight_t flight = {0};
    test_check(flight_init(&flight, &cfg) == FLIGHT_OK, "flight starts in a volume");
    flight_command_t command = {.throttle = 1, .lift = 1, .tilt = 0.1f};
    test_check(flight_latch(&flight, &command) == FLIGHT_OK, "bounded flight latches");
    vec3_t last = flight.state.motion.position;
    bool inside = true;
    bool connected = true;
    bool returned = false;
    for (size_t i = 0; i < 10 * FLIGHT_TEST_HZ; i++) {
        flight_path_t path = {0};
        inside = flight_step(&flight, &path, FLIGHT_TEST_STEP_S) == FLIGHT_OK && inside;
        connected = vec_near(path.from, last, 0) && connected;
        last = path.to;
        inside = fabsf(last.x) <= 20 && fabsf(last.z) <= 20 && last.y >= 40 && last.y <= 80 &&
                 inside;
        returned = returned || flight_velocity(&flight.state).z > 1;
    }
    test_check(inside, "flight stays inside its volume");
    test_check(connected && vec_near(last, flight.state.motion.position, 0),
               "each line starts where the last one ended");
    test_check(returned, "a wall turns the craft around");
}

static void test_flight_resets(void)
{
    flight_t flight = test_flight_make();
    flight_t start = flight;
    flight_command_t command = {.turn = 1, .throttle = 1, .look_pitch_rad = 0.5f};
    test_flight_hold(&flight, command, 10);
    test_check(flight_latch(&flight, &command) == FLIGHT_OK, "input waits for a step");
    flight_reset(&flight);
    test_check(test_flight_is_same(&flight, &start), "reset restores the starting pose");
    test_check(flight_step(&flight, NULL, FLIGHT_TEST_STEP_S) == FLIGHT_OK &&
               test_flight_is_same(&flight, &start), "reset drops waiting and held input");
}

static flight_command_t test_flight_script(size_t step)
{
    static const float axis[] = {-1, 0, 0.3f, 1, 0, -0.6f, 0.8f};
    enum { COUNT = sizeof(axis) / sizeof(axis[0]) };
    return (flight_command_t){
        .turn = axis[step / 20 % COUNT], .tilt = axis[step / 13 % COUNT],
        .lift = axis[step / 31 % COUNT], .throttle = axis[step / 47 % COUNT],
        .brake = step % 200 < 12 ? 0.7f : 0, .boost = step % 150 < 40,
        .look_yaw_rad = axis[step % COUNT] * 0.01f, .look_pitch_rad = axis[step / 3 % COUNT] * 0.01f
    };
}

static void test_flight_replay(void)
{
    flight_t live = test_flight_make();
    flight_t replay = live;
    flight_t resumed = live;
    bool same = true;
    for (size_t i = 0; i < FLIGHT_TEST_REPLAY_STEPS; i++) {
        flight_command_t command = test_flight_script(i);
        if (i == FLIGHT_TEST_REPLAY_STEPS / 2)
            resumed = live;
        test_flight_hold(&live, command, 1);
        test_flight_hold(&replay, command, 1);
        if (i >= FLIGHT_TEST_REPLAY_STEPS / 2)
            test_flight_hold(&resumed, command, 1);
        same = test_flight_is_same(&live, &replay) && same;
    }
    test_check(same, "a replay repeats every step");
    test_check(test_flight_is_same(&live, &resumed), "a checkpoint resumes the same flight");

    /* With held keys the frame pattern does not matter, only the steps. */
    flight_command_t held = {.turn = 0.4f, .throttle = 1, .tilt = 0.2f};
    flight_t frames = test_flight_make();
    flight_t steps = test_flight_make();
    test_flight_hold(&frames, held, 90);
    for (size_t i = 0; i < 90; i++) {
        test_check(flight_latch(&steps, &held) == FLIGHT_OK, "a frame without a step latches");
        test_flight_hold(&steps, held, 1);
    }
    test_check(test_flight_is_same(&frames, &steps), "motion ignores the frame rate");
}
