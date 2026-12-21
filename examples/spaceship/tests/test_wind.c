/* Exercise airflow, gusts and joint continuity without a window. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wind.h"

enum {
    TEST_HZ = SPACESHIP_PILOT_HZ,
    TEST_SETTLE_STEPS = 2 * TEST_HZ,
    TEST_TAIL = WINDSOCK_BANDS - 1
};
static const float TEST_STEP_S = 1.0f / (float)TEST_HZ;
static const float TEST_EPSILON_M = 0.0001f;
static const vec3_t TEST_FORWARD_WIND = { .z = 8 };

/* Check signed thrust and world lift in the ship's own frame under pitch and bank. */
static bool test_flight(void);

/* Holds the same local airflow long enough for the cloth to settle. */
static windsock_t test_settle(windsock_t state, vec3_t wind);

/* Tests lift, an idle frame and the return to a hanging pose after braking. */
static bool test_lift(void);

/* Checks that a turn travels down the cloth while each joint stays connected. */
static bool test_turn(void);

/* Checks the endpoints of adjacent bands in a pose based at the origin. */
static bool test_connected(windsock_pose_t pose);

/* Checks each preview at one quarter of its rise, then lets the HUD label expire. */
static bool test_gust(windsock_t state, ease_kind_t kind);

/* Cycles all curves from rest through the first repeated label. */
static bool test_gusts(void);

int main(void)
{
    if (!test_flight()) {
        fprintf(stderr, "flight velocity mapped to incorrect local airflow\n");
        return EXIT_FAILURE;
    }
    if (!test_lift()) {
        fprintf(stderr, "windsock failed to lift, hold or settle\n");
        return EXIT_FAILURE;
    }
    if (!test_turn()) {
        fprintf(stderr, "windsock failed to trail through a turn\n");
        return EXIT_FAILURE;
    }
    if (!test_gusts()) {
        fprintf(stderr, "windsock preview did not cycle through the easing curves\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

static bool test_flight(void)
{
    const float quarter_turn = MAT_PI / 2;
    const float epsilon_mps = 0.0001f;
    spaceship_pilot_t pilot = {.speed_mps = -8, .vertical_mps = 4};
    windsock_t reverse = windsock_flight((windsock_t){0}, &pilot, 1);
    if (!vec_near(reverse.wind_mps, vec_make(0, -4, -8), epsilon_mps))
        return false;
    pilot.speed_mps = 8;
    pilot.yaw_rad = quarter_turn;
    pilot.roll_rad = quarter_turn;
    windsock_t banked = windsock_flight((windsock_t){0}, &pilot, 1);
    if (!vec_near(banked.wind_mps, vec_make(-4, 0, 8), epsilon_mps))
        return false;
    pilot.pitch_rad = quarter_turn;
    windsock_t climbing = windsock_flight((windsock_t){0}, &pilot, 1);
    return vec_near(climbing.wind_mps, vec_make(0, 0, 12), epsilon_mps);
}

static windsock_t test_settle(windsock_t state, vec3_t wind)
{
    for (size_t i = 0; i < TEST_SETTLE_STEPS; i++) {
        state = windsock_step(state, wind, TEST_STEP_S);
    }
    return state;
}

static bool test_lift(void)
{
    windsock_t moving = test_settle((windsock_t){0}, TEST_FORWARD_WIND);
    windsock_t paused = windsock_step(moving, vec_zero(), 0);
    windsock_t stopped = test_settle(moving, vec_zero());
    windsock_pose_t rest = windsock_pose((windsock_t){0}, vec_zero());
    windsock_pose_t raised = windsock_pose(moving, vec_zero());
    windsock_pose_t held = windsock_pose(paused, vec_zero());
    windsock_pose_t settled = windsock_pose(stopped, vec_zero());
    vec3_t tip = raised.bands[TEST_TAIL].position;
    vec3_t paused_tip = held.bands[TEST_TAIL].position;
    return tip.z > 0.6f && tip.y > -0.2f &&
           raised.bands[0].scale.y > rest.bands[0].scale.y &&
           tip.x == paused_tip.x && tip.y == paused_tip.y && tip.z == paused_tip.z &&
           vec_near(settled.bands[TEST_TAIL].position, rest.bands[TEST_TAIL].position,
                    TEST_EPSILON_M);
}

static bool test_turn(void)
{
    windsock_t state = test_settle((windsock_t){0}, TEST_FORWARD_WIND);
    vec3_t left = vec_make(-8, 0, 0);
    state = windsock_step(state, left, TEST_STEP_S);
    if (!(state.bands[0].yaw_rad < state.bands[TEST_TAIL].yaw_rad))
        return false;
    for (size_t i = 0; i < TEST_HZ; i++) {
        state = windsock_step(state, left, TEST_STEP_S);
        if (!test_connected(windsock_pose(state, vec_zero())))
            return false;
    }
    windsock_pose_t turned = windsock_pose(state, vec_zero());
    return turned.bands[TEST_TAIL].position.x < -0.6f;
}

static bool test_connected(windsock_pose_t pose)
{
    vec3_t joint = vec_zero();
    for (size_t i = 0; i < WINDSOCK_BANDS; i++) {
        windsock_transform_t band = pose.bands[i];
        mat4_t rotation = quat_matrix(band.rotation);
        vec3_t half = vec_scale(mat_forward(rotation), band.scale.z * 0.5f);
        float gap = vec_length(vec_sub(vec_add(band.position, half), joint));
        if (!isfinite(gap) || gap > TEST_EPSILON_M)
            return false;
        joint = vec_sub(band.position, half);
    }
    return true;
}

static bool test_gust(windsock_t state, ease_kind_t kind)
{
    const char *label = windsock_label(&state);
    if (label == NULL || label[0] == '\0')
        return false;
    float duration_s = state.remaining_s;
    float dt_s = duration_s * 0.125f;
    windsock_t sample = windsock_step(state, vec_zero(), dt_s);
    windsock_t peak = windsock_step(state, vec_zero(), duration_s * 0.5f);
    windsock_t end = windsock_step(state, vec_zero(), duration_s);
    /* Compare at the same timestep so the airflow filter contributes the same weight. */
    windsock_t constant = windsock_step((windsock_t){0}, vec_make(-1, 0, 0), dt_s);
    float expected = constant.wind_mps.x * 5 * ease_eval(kind, 0.25f);
    return fabsf(sample.wind_mps.x - expected) < 0.0001f &&
           peak.wind_mps.x < -4 && windsock_label(&end) == NULL;
}

static bool test_gusts(void)
{
    windsock_t state = {0};
    if (windsock_label(&state) != NULL)
        return false;
    for (size_t i = 0; i < EASE_COUNT; i++) {
        state = windsock_gust(state);
        if (!test_gust(state, (ease_kind_t)i))
            return false;
    }
    state = windsock_gust(state);
    const char *label = windsock_label(&state);
    return label != NULL && strcmp(label, "LINEAR") == 0;
}
