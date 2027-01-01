/* Exercise the flight bindings, fixed clock and displayed poses used by Spaceship. */
#include <math.h>
#include <stdio.h>

#include "view.h"

/* Ensure command, step, gate and presentation failures remain distinguishable. */
static bool test_failures(void);

/* Feed just one physical axis at a time, including both possible brake triggers. */
static bool test_pad(void);

/* A rightward drag turns right only with a primary or secondary button. */
static bool test_drag(void);

/* Place a hull and its tail without loading any GPU assets. */
static bool test_place(spaceship_view_t *view, spaceship_course_t *course);

/* Check display response before any tick and at the first tick boundary. */
static bool test_preview(void);

/* The ship and eye should trail wall time by one fixed tick, including at launch.
 * Check each displayed frame at a non-divisor of the fixed rate. */
static bool test_display(size_t hz);

/* Keep the camera near a distant pilot without moving the simulation. */
static bool test_distant_flight(void);

/* Snap to launch after a moving frame, then turn halfway into the first displayed step. */
static bool test_reset(spaceship_view_t *view, spaceship_course_t *course);

int main(void)
{
    if (!test_pad() || !test_drag() || !test_preview() || !test_display(75) ||
        !test_display(144) || !test_distant_flight() || !test_failures())
        return 1;
    flight_t flight;
    timestep_t clock;
    input_t input;
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    gate_t first = {.center = {0, 60, -1}, .facing = {0, 0, -1}};
    gate_course_t course = {.gates = &first, .capacity = 1, .count = 1, .radius_m = 9};
    if (flight_init(&flight, &SHIP_FLIGHT) != FLIGHT_OK ||
        timestep_init(&clock, SHIP_CLOCK) != TIMESTEP_OK ||
        input_init(&input, SHIP_MAP) != INPUT_OK)
        return 1;
    input_feed_key(&input, INPUT_KEY_W, true);
    input_feed_key(&input, INPUT_KEY_D, true);
    input_feed_key(&input, INPUT_KEY_SPACE, true);
    input_feed_key(&input, INPUT_KEY_C, true);
    if (!input_is_pressed(&input, SHIP_CAMERA))
        return 1;
    for (size_t frame = 0; frame < 120; ++frame) {
        size_t steps = 0;
        float frame_s = SHIP_CLOCK.step_s / 2;
        if (spaceship_latch(&flight, &input, frame_s) != PILOT_OK ||
            timestep_advance(&clock, &steps, frame_s) != TIMESTEP_OK || steps != frame % 2)
            return 1;
        if (steps && spaceship_tick(&pilot, &flight, &course, SHIP_CLOCK.step_s) != PILOT_OK)
            return 1;
        input_end_frame(&input);
    }
    physics_kinematic_t motion = pilot.state.motion;
    if (motion.position.x <= 0 || motion.position.y <= 60 || motion.yaw_rad >= 0 ||
        motion.speed_mps < 20 || pilot.state.roll_rad >= 0 ||
        !gate_is_finished(&course, &pilot.run))
        return 1;
    input_feed_pad_button(&input, INPUT_PAD_EAST, true);
    return input_is_pressed(&input, SHIP_RESET) && !input_is_pressed(&input, SHIP_CAMERA) ? 0 : 1;
}

static bool test_failures(void)
{
    static spaceship_view_t view;
    spaceship_course_t course = {0};
    spaceship_pilot_t pilot = {0};
    spaceship_pilot_reset(&pilot);
    flight_command_t invalid = {.throttle = NAN};
    flight_command_t idle = {0};
    const gate_course_t *gates = &course.route.course;
    if (spaceship_replay(&pilot, invalid, gates, SHIP_CLOCK.step_s) != PILOT_ERR_COMMAND ||
        spaceship_replay(&pilot, idle, gates, -1) != PILOT_ERR_STEP ||
        spaceship_replay(&pilot, idle, gates, SHIP_CLOCK.step_s) != PILOT_ERR_GATES)
        return false;
    if (!test_place(&view, &course))
        return false;
    course.bands[0] = NN_NONE;
    if (spaceship_view_snap(&view, &course, &pilot) != VIEW_ERR_BAND)
        return false;
    course.ship = NN_NONE;
    return spaceship_view_snap(&view, &course, &pilot) == VIEW_ERR_HULL;
}

static bool test_pad(void)
{
    static const struct {
        input_source_t axis;
        float value;
        flight_command_t expected;
    } cases[] = {
        {INPUT_SOURCE_PAD_LEFT_X, 1, {.turn = -1}},
        {INPUT_SOURCE_PAD_LEFT_Y, -1, {.tilt = 1}},
        {INPUT_SOURCE_PAD_RIGHT_Y, -1, {.throttle = 1}},
        {INPUT_SOURCE_PAD_LEFT_TRIGGER, 1, {.brake = 1}},
        {INPUT_SOURCE_PAD_RIGHT_TRIGGER, 1, {.brake = 0}}
    };
    input_t input;
    flight_t flight;
    if (input_init(&input, SHIP_MAP) != INPUT_OK || flight_init(&flight, &SHIP_FLIGHT) != FLIGHT_OK)
        return false;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        input_clear_pad(&input);
        flight_reset(&flight);
        input_feed_pad_axis(&input, cases[i].axis, cases[i].value);
        if (spaceship_latch(&flight, &input, SHIP_CLOCK.step_s) != PILOT_OK)
            return false;
        flight_command_t expected = cases[i].expected;
        flight_command_t actual = flight.command;
        if (actual.turn != expected.turn || actual.tilt != expected.tilt ||
            actual.throttle != expected.throttle || actual.brake != expected.brake) {
            fprintf(stderr, "Unexpected gamepad command for case %zu.\n", i);
            return false;
        }
    }
    return true;
}

static bool test_drag(void)
{
    for (size_t button = 0; button <= INPUT_MOUSE_BUTTONS; ++button) {
        flight_t flight;
        input_t input;
        if (flight_init(&flight, &SHIP_FLIGHT) != FLIGHT_OK ||
            input_init(&input, SHIP_MAP) != INPUT_OK)
            return false;
        if (button)
            input_feed_button(&input, button, true);
        input_feed_motion(&input, (input_motion_t){.delta_x = 10});
        bool drag = button == 1 || button == 3;
        if (spaceship_latch(&flight, &input, SHIP_CLOCK.step_s) != PILOT_OK ||
            (drag ? flight.command.look_yaw_rad >= 0 : flight.command.look_yaw_rad != 0) ||
            flight_step(&flight, NULL, SHIP_CLOCK.step_s) != FLIGHT_OK ||
            (drag ? flight.state.roll_rad >= 0 : flight.state.roll_rad != 0)) {
            fprintf(stderr, "Unexpected mouse turn for button %zu.\n", button);
            return false;
        }
    }
    return true;
}

static bool test_place(spaceship_view_t *view, spaceship_course_t *course)
{
    course->route.records[0] = (gate_t){.center = {0, 60, -62}, .facing = {0, 0, -1}};
    course->route.course = (gate_course_t){
        .gates = course->route.records, .capacity = 1, .count = 1, .radius_m = 9
    };
    if (spaceship_view_init(view) != VIEW_OK ||
        windsock_init(&course->wind, &SHIP_CLOTH) != WINDSOCK_OK ||
        scene_add(&view->scene, &course->ship, NN_NONE) != SCENE_OK)
        return false;
    for (size_t i = 0; i < WINDSOCK_BANDS; ++i) {
        if (scene_add(&view->scene, &course->bands[i], course->ship) != SCENE_OK)
            return false;
    }
    return true;
}

static bool test_preview(void)
{
    static spaceship_view_t view;
    spaceship_course_t course = {0};
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    flight_t flight;
    input_t input;
    if (!test_place(&view, &course) || spaceship_view_snap(&view, &course, &pilot) != VIEW_OK ||
        flight_init(&flight, &SHIP_FLIGHT) != FLIGHT_OK || input_init(&input, SHIP_MAP) != INPUT_OK)
        return false;
    input_feed_button(&input, 1, true);
    input_feed_motion(&input, (input_motion_t){.delta_x = 50});
    spaceship_frame_t frame = {&flight, 0.5f};
    vec3_t eye, angles;
    if (spaceship_latch(&flight, &input, SHIP_CLOCK.step_s / 2) != PILOT_OK ||
        spaceship_view_present(&view, &course, &pilot, frame) != VIEW_OK ||
        scene_world_position(&view.display, &eye, view.camera.node.slot) != SCENE_OK ||
        fabsf(atan2f(eye.x, eye.z) + 0.2f) > 0.0001f ||
        scene_euler(&view.display, &angles, course.ship) != SCENE_OK ||
        fabsf(angles.y + 0.2f) > 0.0001f ||
        scene_euler(&view.scene, &angles, course.ship) != SCENE_OK || angles.y != 0 ||
        pilot.state.motion.yaw_rad != 0 || !flight.pending)
        return false;
    flight_t reference = flight;
    frame.alpha = 0;
    vec3_t next;
    return flight_step(&reference, NULL, SHIP_CLOCK.step_s) == FLIGHT_OK &&
           spaceship_view_step(&view, &course, &pilot, &flight) == VIEW_OK &&
           spaceship_view_present(&view, &course, &pilot, frame) == VIEW_OK &&
           scene_world_position(&view.display, &next, view.camera.node.slot) == SCENE_OK &&
           vec_near(eye, next, 0.0001f) && !flight.pending &&
           scene_euler(&view.display, &angles, course.ship) == SCENE_OK &&
           fabsf(angles.y + 0.2f) < 0.0001f &&
           pilot.state.motion.yaw_rad == reference.state.motion.yaw_rad;
}

static bool test_display(size_t hz)
{
    static spaceship_view_t view;
    spaceship_course_t course = {0};
    flight_cfg_t cfg = SHIP_FLIGHT;
    cfg.start.motion.speed_mps = cfg.tuning.cruise_mps;
    spaceship_pilot_t pilot = {.state = cfg.start, .wide = true};
    flight_t flight;
    timestep_t clock;
    if (!test_place(&view, &course) || spaceship_view_snap(&view, &course, &pilot) != VIEW_OK ||
        flight_init(&flight, &cfg) != FLIGHT_OK || timestep_init(&clock, SHIP_CLOCK) != TIMESTEP_OK)
        return false;
    float frame_s = 1.0f / (float)hz;
    float arm = 0;
    for (size_t frame = 1; frame <= hz; ++frame) {
        size_t steps = 0;
        if (flight_latch(&flight, &(flight_command_t){.throttle = 1}) != FLIGHT_OK ||
            timestep_advance(&clock, &steps, frame_s) != TIMESTEP_OK)
            return false;
        for (size_t i = 0; i < steps; ++i) {
            if (spaceship_view_step(&view, &course, &pilot, &flight) != VIEW_OK)
                return false;
        }
        vec3_t ship, eye;
        spaceship_frame_t display = {&flight, timestep_alpha(&clock)};
        if (spaceship_view_present(&view, &course, &pilot, display) != VIEW_OK ||
            scene_world_position(&view.display, &ship, course.ship) != SCENE_OK ||
            scene_world_position(&view.display, &eye, view.camera.node.slot) != SCENE_OK)
            return false;
        float time = fmaxf(0, (float)frame * frame_s - SHIP_CLOCK.step_s);
        float expected = -cfg.tuning.cruise_mps * time;
        if (frame == 1)
            arm = eye.z - ship.z;
        if (fabsf(ship.z - expected) > 0.0001f || fabsf(eye.z - expected - arm) > 0.0001f) {
            fprintf(stderr, "Uneven flight at %zu Hz, frame %zu.\n", hz, frame);
            return false;
        }
    }
    return test_reset(&view, &course);
}

static bool test_reset(spaceship_view_t *view, spaceship_course_t *course)
{
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    timestep_t clock;
    flight_t flight;
    vec3_t ship;
    vec3_t eye;
    if (timestep_init(&clock, SHIP_CLOCK) != TIMESTEP_OK ||
        flight_init(&flight, &SHIP_FLIGHT) != FLIGHT_OK ||
        spaceship_view_snap(view, course, &pilot) != VIEW_OK ||
        spaceship_view_present(view, course, &pilot, (spaceship_frame_t){0}) != VIEW_OK ||
        scene_world_position(&view->display, &ship, course->ship) != SCENE_OK ||
        scene_world_position(&view->display, &eye, view->camera.node.slot) != SCENE_OK ||
        !vec_near(ship, SHIP_FLIGHT.start.motion.position, 0) ||
        !vec_near(eye, vec_make(0, 63.8f, 13), 0.001f))
        return false;
    size_t steps = 0;
    vec3_t angles;
    if (timestep_advance(&clock, &steps, SHIP_CLOCK.step_s * 1.5f) != TIMESTEP_OK || steps != 1)
        return false;
    spaceship_frame_t display = {&flight, timestep_alpha(&clock)};
    return flight_latch(&flight, &(flight_command_t){.turn = 1}) == FLIGHT_OK &&
           spaceship_view_step(view, course, &pilot, &flight) == VIEW_OK &&
           spaceship_view_present(view, course, &pilot, display) == VIEW_OK &&
           scene_euler(&view->display, &angles, course->ship) == SCENE_OK &&
           angles.y > 0 && angles.y < pilot.state.motion.yaw_rad &&
           scene_world_position(&view->display, &eye, view->camera.node.slot) == SCENE_OK &&
           fabsf(atan2f(eye.x, eye.z) - angles.y) < 0.0001f;
}

static bool test_distant_flight(void)
{
    static spaceship_view_t view;
    spaceship_course_t course = {0};
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    pilot.wide = false;
    vec3_t position = {10485760, 60, -10485760};
    pilot.state.motion.position = position;
    if (!test_place(&view, &course) || spaceship_view_snap(&view, &course, &pilot) != VIEW_OK ||
        spaceship_view_present(&view, &course, &pilot, (spaceship_frame_t){0}) != VIEW_OK)
        return false;
    vec3_t eye;
    vec3_t ship;
    scene_point_t absolute;
    return scene_world_position(&view.display, &eye, view.camera.node.slot) == SCENE_OK &&
           scene_world_position(&view.display, &ship, course.ship) == SCENE_OK &&
           vec_near(eye, vec_make(0, 62.45f, 8.8f), 0.001f) &&
           vec_near(ship, vec_make(0, 60, 0), 0) &&
           scene_to_absolute(&view.display, &absolute, ship) == SCENE_OK &&
           absolute.x == position.x && absolute.z == position.z &&
           vec_near(pilot.state.motion.position, position, 0) &&
           view.scene.origin.x == position.x && view.scene.origin.z == position.z;
}
