/* Map controls to fixed flight steps shared by the pilot and replay. */

#include <assert.h>

#include "pilot.h"

static const input_axis_bind_t SHIP_AXES[] = {
    {SHIP_TURN, INPUT_SOURCE_KEYS, INPUT_KEY_A, INPUT_KEY_D},
    {SHIP_TURN, INPUT_SOURCE_KEYS, INPUT_KEY_LEFT, INPUT_KEY_RIGHT},
    {SHIP_TILT, INPUT_SOURCE_KEYS, INPUT_KEY_UP, INPUT_KEY_DOWN},
    {SHIP_LIFT, INPUT_SOURCE_KEYS, INPUT_KEY_SPACE, INPUT_KEY_Q},
    {SHIP_LIFT, INPUT_SOURCE_KEYS, INPUT_KEY_NONE, INPUT_KEY_LCTRL},
    {SHIP_LIFT, INPUT_SOURCE_KEYS, INPUT_KEY_NONE, INPUT_KEY_RCTRL},
    {SHIP_LIFT, INPUT_SOURCE_KEYS, INPUT_PAD_RIGHT_SHOULDER, INPUT_PAD_LEFT_SHOULDER},
    {SHIP_THRUST, INPUT_SOURCE_KEYS, INPUT_KEY_W, INPUT_KEY_S},
    {SHIP_BOOST, INPUT_SOURCE_KEYS, INPUT_KEY_LSHIFT, INPUT_KEY_NONE},
    {SHIP_BOOST, INPUT_SOURCE_KEYS, INPUT_KEY_RSHIFT, INPUT_KEY_NONE},
    {SHIP_BOOST, INPUT_SOURCE_KEYS, INPUT_PAD_SOUTH, INPUT_KEY_NONE},
    {.action = SHIP_LOOK_X, .source = INPUT_SOURCE_MOUSE_X},
    {.action = SHIP_LOOK_Y, .source = INPUT_SOURCE_MOUSE_Y},
    {.action = SHIP_STICK_X, .source = INPUT_SOURCE_PAD_LEFT_X},
    {.action = SHIP_STICK_Y, .source = INPUT_SOURCE_PAD_LEFT_Y},
    {.action = SHIP_STICK_POWER, .source = INPUT_SOURCE_PAD_RIGHT_Y},
    {.action = SHIP_BRAKE, .source = INPUT_SOURCE_PAD_LEFT_TRIGGER}
};

static const input_edge_bind_t SHIP_EDGES[] = {
    {SHIP_INSPECT, INPUT_KEY_I}, {SHIP_PREVIOUS, INPUT_KEY_J}, {SHIP_NEXT, INPUT_KEY_K},
    {SHIP_SEAT, INPUT_KEY_TAB},
#ifndef __EMSCRIPTEN__
    {SHIP_RELOAD, INPUT_KEY_F5},
#endif
    {SHIP_RESET, INPUT_KEY_R}, {SHIP_RESET, INPUT_PAD_EAST},
    {SHIP_CAMERA, INPUT_KEY_C}, {SHIP_CAMERA, INPUT_PAD_WEST},
    {SHIP_GUST, INPUT_KEY_F2}, {SHIP_FILTER, INPUT_KEY_F3}, {SHIP_QUIT, INPUT_KEY_ESCAPE},
    {SHIP_BOOST, INPUT_KEY_LSHIFT}, {SHIP_BOOST, INPUT_KEY_RSHIFT}, {SHIP_BOOST, INPUT_PAD_SOUTH}
};

const input_map_t SHIP_MAP = {
    .axes = SHIP_AXES, .axis_count = sizeof(SHIP_AXES) / sizeof(SHIP_AXES[0]),
    .edges = SHIP_EDGES, .edge_count = sizeof(SHIP_EDGES) / sizeof(SHIP_EDGES[0]),
    .left_stick = {.inner = 0.12f}, .right_stick = {.inner = 0.12f}
};

const timestep_cfg_t SHIP_CLOCK = {
    .step_s = 1.0f / (float)SPACESHIP_PILOT_HZ, .max_frame_s = 0.1f, .max_steps = 12
};

const flight_cfg_t SHIP_FLIGHT = {
    .actions = {SHIP_TURN, SHIP_TILT, SHIP_LIFT, SHIP_THRUST, SHIP_BRAKE,
                SHIP_BOOST, SHIP_LOOK_X, SHIP_LOOK_Y},
    .tuning = {
        .yaw_rad_s = 1.55f, .pitch_rad_s = 1.1f, .pitch_limit_rad = 1.08f,
        .look_yaw_per_px = 0.004f, .look_pitch_per_px = 0.004f,
        .bank_rad = 0.58f, .bank_s = 0.055f, .look_bank_rad_s = 1.6f,
        .lift_mps = 19, .lift_mps2 = 95, .cruise_mps = 44, .boost_mps = 100,
        .reverse_mps = 17, .drive_mps2 = 52, .boost_mps2 = 98, .brake_mps2 = 108,
        .reverse_mps2 = 35, .coast_mps2 = 12, .coast_per_s = 0.5f
    },
    .start = {.motion = {.position = {0, 60, 0}}},
    .bounded = true,
    .volume = {.horizontal = {-1800, 1800, -1800, 1800}, .min_y = 8, .max_y = 1250,
               .restitution = 0.4f}
};

void spaceship_pilot_reset(spaceship_pilot_t *pilot)
{
    assert(pilot);
    *pilot = (spaceship_pilot_t){.state = SHIP_FLIGHT.start, .wide = true};
}

pilot_status_t spaceship_latch(flight_t *flight, const input_t *input, float frame_s)
{
    if (!flight || !input)
        return PILOT_ERR_ARG;
    flight_command_t command = flight_read(flight, input, frame_s);
    command.turn = vec_clampf(command.turn - input_axis(input, SHIP_STICK_X), -1, 1);
    command.tilt = vec_clampf(command.tilt - input_axis(input, SHIP_STICK_Y), -1, 1);
    command.throttle = vec_clampf(command.throttle - input_axis(input, SHIP_STICK_POWER), -1, 1);
    if (!input->mouse_held[0] && !input->mouse_held[INPUT_MOUSE_BUTTONS - 1]) {
        command.look_yaw_rad = 0;
        command.look_pitch_rad = 0;
    }
    return flight_latch(flight, &command) == FLIGHT_OK ? PILOT_OK : PILOT_ERR_COMMAND;
}

pilot_status_t spaceship_tick(spaceship_pilot_t *pilot, flight_t *flight,
                              const gate_course_t *course, float step_s)
{
    if (!pilot || !flight || !course)
        return PILOT_ERR_ARG;
    flight_path_t path = {0};
    if (flight_step(flight, &path, step_s) != FLIGHT_OK)
        return PILOT_ERR_STEP;
    pilot->state = flight->state;
    gate_move_t move = {.from = path.from, .to = path.to, .dt_s = step_s};
    return gate_advance(course, &pilot->run, move) == GATE_OK ? PILOT_OK : PILOT_ERR_GATES;
}

pilot_status_t spaceship_replay(spaceship_pilot_t *pilot, flight_command_t command,
                                const gate_course_t *course, float step_s)
{
    if (!pilot || !course)
        return PILOT_ERR_ARG;
    flight_t flight = {0};
    if (flight_init(&flight, &SHIP_FLIGHT) != FLIGHT_OK)
        return PILOT_ERR_CONFIG;
    flight.state = pilot->state;
    if (flight_latch(&flight, &command) != FLIGHT_OK)
        return PILOT_ERR_COMMAND;
    return spaceship_tick(pilot, &flight, course, step_s);
}
