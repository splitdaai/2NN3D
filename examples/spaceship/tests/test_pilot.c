#include <stdio.h>

#include "pilot.h"

enum { TEST_HZ = 60 };
static const float TICK_S = 1.0f / (float)TEST_HZ;
static const vec3_t STRAIGHT_GATES[SPACESHIP_GATE_COUNT] = {
    {0, 60, -14}, {0, 60, -25}, {0, 60, -36},
    {0, 60, -47}, {0, 60, -58}, {0, 60, -69}
};

/* Run a fixed number of frames, matching the game's edge-clearing contract. */
static void run_frames(spaceship_pilot_t *pilot, input_t *input, const vec3_t *gates,
                       size_t frames);

/* Verify that held thrust, brake and lift affect signed world-space motion. */
static bool check_motion(void);

/* A reverse step switches to reverse acceleration as speed crosses zero. */
static bool check_brake_transition(void);

/* The pilot and engine use opposite yaw signs. Check the return path at the right wall. */
static bool check_course_bounds(void);

/* Register a swept pass through the course and restore the original camera preset. */
static bool check_course_and_reset(void);

int main(void)
{
    if (!check_motion() || !check_brake_transition()) {
        fputs("Spaceship thrust, steer, boost, brake or reverse disagrees with flight.\n", stderr);
        return 1;
    }
    if (!check_course_bounds()) {
        fputs("Spaceship did not turn back inside the course.\n", stderr);
        return 1;
    }
    if (!check_course_and_reset()) {
        fputs("Spaceship did not complete the six checkpoints and restore its spawn.\n", stderr);
        return 1;
    }
    return 0;
}

static void run_frames(spaceship_pilot_t *pilot, input_t *input, const vec3_t *gates,
                       size_t frames)
{
    spaceship_controls_t controls = {.input = input};
    for (size_t frame = 0; frame < frames; ++frame) {
        spaceship_pilot_step(pilot, controls, gates, TICK_S);
        input_end_frame(input);
    }
}

static bool check_motion(void)
{
    input_t input = {0};
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    input_feed_key(&input, INPUT_KEY_W, true);
    run_frames(&pilot, &input, STRAIGHT_GATES, TEST_HZ);
    if (pilot.speed_mps <= 40 || pilot.position.z >= -20 || pilot.boost)
        return false;
    input_feed_key(&input, INPUT_KEY_D, true);
    input_feed_key(&input, INPUT_KEY_SPACE, true);
    input_feed_pad_button(&input, INPUT_PAD_SOUTH, true);
    run_frames(&pilot, &input, STRAIGHT_GATES, TEST_HZ / 2);
    if (!pilot.boost || pilot.speed_mps <= 80 || pilot.position.x <= 5 ||
        pilot.position.y <= 64 || pilot.yaw_rad <= 0.5f || pilot.roll_rad >= -0.4f)
        return false;
    input_feed_pad_button(&input, INPUT_PAD_SOUTH, false);
    input_feed_key(&input, INPUT_KEY_D, false);
    input_feed_key(&input, INPUT_KEY_SPACE, false);
    input_feed_key(&input, INPUT_KEY_S, true);
    run_frames(&pilot, &input, STRAIGHT_GATES, TEST_HZ);
    if (pilot.speed_mps != 0 || pilot.boost)
        return false;
    input_feed_key(&input, INPUT_KEY_W, false);
    run_frames(&pilot, &input, STRAIGHT_GATES, TEST_HZ);
    return pilot.speed_mps < -10;
}

static bool check_brake_transition(void)
{
    input_t input = {0};
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    pilot.speed_mps = 0.9f;
    input_feed_key(&input, INPUT_KEY_S, true);
    spaceship_controls_t controls = {.input = &input};
    spaceship_pilot_step(&pilot, controls, STRAIGHT_GATES, 0.1f);
    return pilot.speed_mps > -4 && pilot.speed_mps < -3;
}

static bool check_course_bounds(void)
{
    input_t input = {0};
    spaceship_controls_t controls = {.input = &input};
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    pilot.position.x = SPACESHIP_EDGE_M;
    pilot.position.y = SPACESHIP_LOW_M;
    pilot.yaw_rad = 0.5f;
    pilot.pitch_rad = -0.25f;
    pilot.speed_mps = 40;
    pilot.vertical_mps = -10;
    if (!spaceship_pilot_step(&pilot, controls, STRAIGHT_GATES, TICK_S))
        return false;
    return pilot.position.x < SPACESHIP_EDGE_M && pilot.position.y > SPACESHIP_LOW_M &&
           pilot.yaw_rad < 0 && pilot.pitch_rad > 0 && pilot.vertical_mps > 0 &&
           pilot.vertical_mps < 4;
}

static bool check_course_and_reset(void)
{
    input_t input = {0};
    spaceship_pilot_t pilot, spawn;
    spaceship_pilot_reset(&pilot);
    spawn = pilot;
    input_feed_key(&input, INPUT_KEY_C, true);
    run_frames(&pilot, &input, STRAIGHT_GATES, 1);
    if (pilot.wide)
        return false;
    input_feed_key(&input, INPUT_KEY_W, true);
    run_frames(&pilot, &input, STRAIGHT_GATES, 3 * TEST_HZ);
    if (pilot.gate != SPACESHIP_GATE_COUNT || pilot.finish_s <= 1 ||
        pilot.finish_s >= pilot.elapsed_s)
        return false;
    input_feed_pad_button(&input, INPUT_PAD_EAST, true);
    run_frames(&pilot, &input, STRAIGHT_GATES, 1);
    return pilot.gate == 0 && pilot.speed_mps == 0 && pilot.elapsed_s == 0 &&
           pilot.position.x == spawn.position.x && pilot.position.y == spawn.position.y &&
           pilot.position.z == spawn.position.z && pilot.wide;
}
