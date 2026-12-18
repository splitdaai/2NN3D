/* The ship's airflow indicator follows its motion without changing the flight path. */

#include <assert.h>
#include <math.h>
#include <stddef.h>

#include "wind.h"

static const float WINDSOCK_FULL_MPS = 6.0f;
static const float WINDSOCK_TURN_MIN_MPS = 0.15f;
static const float WINDSOCK_FILTER_S = 0.045f;
static const float WINDSOCK_TURN_S = 0.06f;
static const float WINDSOCK_FILL_S = 0.12f;
static const float WINDSOCK_HANG_RAD = 1.18f;
static const float WINDSOCK_LIFT_RAD = 1.04f;
static const float WINDSOCK_CLIMB_RAD_PER_MPS = 0.08f;
static const float WINDSOCK_REST_LENGTH_M = 0.18f;
static const float WINDSOCK_STRETCH_M = 0.09f;
static const float WINDSOCK_FLAT = 0.45f;
static const float WINDSOCK_HALF = 0.5f;
static const float WINDSOCK_GUST_S = 2.4f;
static const float WINDSOCK_GUST_MPS = 5.0f;
static const char *const WINDSOCK_CURVES[EASE_COUNT] = {
    [EASE_LINEAR] = "LINEAR",
    [EASE_QUAD_IN] = "QUAD IN",
    [EASE_QUAD_OUT] = "QUAD OUT",
    [EASE_QUAD_IN_OUT] = "QUAD IN-OUT",
    [EASE_CUBIC_IN] = "CUBIC IN",
    [EASE_CUBIC_OUT] = "CUBIC OUT",
    [EASE_CUBIC_IN_OUT] = "CUBIC IN-OUT",
    [EASE_SMOOTHSTEP] = "SMOOTHSTEP",
    [EASE_BACK_OUT] = "BACK OUT",
    [EASE_ELASTIC_OUT] = "ELASTIC OUT",
    [EASE_BOUNCE_OUT] = "BOUNCE OUT"
};
static const float WINDSOCK_WIDTH_M[WINDSOCK_BANDS] = { 0.22f, 0.17f, 0.12f };
static const ease_spring_tuning_t WINDSOCK_TRAIL = {
    .frequency_hz = 2.6f, .damping_ratio = 0.82f
};
static const ease_spring_tuning_t WINDSOCK_LIFT = {
    .frequency_hz = 3.2f, .damping_ratio = 0.74f
};
static const ease_spring_tuning_t WINDSOCK_STRETCH = {
    .frequency_hz = 2.4f, .damping_ratio = 0.65f
};

/* Samples a gust from a live preview, playing the curve forward then backward. */
static float windsock_crosswind(windsock_t state);

/* Maps horizontal speed to lift with a gentle start and a flat maximum. */
static float windsock_pressure(vec3_t wind);

/* Turns a band toward the airflow, holding its last heading in still air. */
static windsock_band_t windsock_turn(windsock_band_t band, vec3_t wind, float dt_s);

windsock_t windsock_gust(windsock_t state)
{
    state.gust = state.gust % EASE_COUNT + 1;
    state.remaining_s = WINDSOCK_GUST_S;
    return state;
}

const char *windsock_label(const windsock_t *state)
{
    if (state == NULL || state->remaining_s <= 0 || state->gust == 0 || state->gust > EASE_COUNT)
        return NULL;
    return WINDSOCK_CURVES[state->gust - 1];
}

windsock_t windsock_step(windsock_t state, vec3_t airflow_mps, float dt_s)
{
    if (!(dt_s > 0))
        return state;
    if (state.remaining_s > 0) {
        state.remaining_s = fmaxf(0, state.remaining_s - dt_s);
        airflow_mps.x -= windsock_crosswind(state);
    }
    state.wind_mps = ease_damp_vec(state.wind_mps, airflow_mps, WINDSOCK_FILTER_S, dt_s);
    state.tail_mps = ease_spring_vec(state.tail_mps, state.wind_mps, WINDSOCK_TRAIL, dt_s);
    float pressure = windsock_pressure(state.wind_mps);
    state.fullness = ease_damp(state.fullness, pressure, WINDSOCK_FILL_S, dt_s);
    state.extension = ease_spring(state.extension, pressure, WINDSOCK_STRETCH, dt_s);

    /* A change of direction reaches the loose end later than the mouth. */
    vec3_t lag = vec_sub(state.tail_mps.value, state.wind_mps);
    for (size_t i = 0; i < WINDSOCK_BANDS; i++) {
        float fraction = (float)i / (float)(WINDSOCK_BANDS - 1);
        vec3_t wind = vec_add(state.wind_mps, vec_scale(lag, fraction));
        state.bands[i] = windsock_turn(state.bands[i], wind, dt_s);
    }
    return state;
}

windsock_t windsock_flight(windsock_t state, const spaceship_pilot_t *pilot, float elapsed_s)
{
    assert(pilot);
    /* Thrust follows local -Z. The vertical thruster always lifts along world +Y. */
    vec3_t angles = vec_make(pilot->pitch_rad, -pilot->yaw_rad, pilot->roll_rad);
    mat4_t axes = quat_matrix(quat_from_euler(angles));
    float lift = pilot->vertical_mps;
    vec3_t wind = vec_make(-lift * mat_right(axes).y, -lift * mat_up_axis(axes).y,
                           pilot->speed_mps + lift * mat_forward(axes).y);
    return windsock_step(state, wind, elapsed_s);
}

windsock_pose_t windsock_pose(windsock_t state, vec3_t tip)
{
    windsock_pose_t pose = {0};
    float length = WINDSOCK_REST_LENGTH_M + WINDSOCK_STRETCH_M * state.extension.value;
    float thickness = WINDSOCK_FLAT + (1 - WINDSOCK_FLAT) * state.fullness;
    for (size_t i = 0; i < WINDSOCK_BANDS; i++) {
        windsock_band_t band = state.bands[i];
        vec3_t angles = vec_make(WINDSOCK_HANG_RAD - band.lift_rad.value, band.yaw_rad, 0);
        quat_t rotation = quat_from_euler(angles);
        vec3_t span = vec_scale(mat_forward(quat_matrix(rotation)), -length);
        pose.bands[i].position = vec_add(tip, vec_scale(span, WINDSOCK_HALF));
        pose.bands[i].rotation = rotation;
        float width_m = WINDSOCK_WIDTH_M[i];
        pose.bands[i].scale = vec_make(width_m, width_m * thickness, length);
        tip = vec_add(tip, span);
    }
    return pose;
}

static float windsock_crosswind(windsock_t state)
{
    assert(state.gust > 0 && state.gust <= EASE_COUNT);
    float elapsed_s = WINDSOCK_GUST_S - state.remaining_s;
    float phase = fminf(elapsed_s, state.remaining_s) / (WINDSOCK_GUST_S * WINDSOCK_HALF);
    return WINDSOCK_GUST_MPS * ease_eval((ease_kind_t)(state.gust - 1), phase);
}

static float windsock_pressure(vec3_t wind)
{
    return ease_eval(EASE_SMOOTHSTEP, hypotf(wind.x, wind.z) / WINDSOCK_FULL_MPS);
}

static windsock_band_t windsock_turn(windsock_band_t band, vec3_t wind, float dt_s)
{
    assert(dt_s > 0);
    if (hypotf(wind.x, wind.z) > WINDSOCK_TURN_MIN_MPS) {
        float yaw = atan2f(wind.x, wind.z);
        band.yaw_rad = ease_damp_angle(band.yaw_rad, yaw, WINDSOCK_TURN_S, dt_s);
    }
    float lift = WINDSOCK_LIFT_RAD * windsock_pressure(wind) + wind.y * WINDSOCK_CLIMB_RAD_PER_MPS;
    band.lift_rad = ease_spring_angle(band.lift_rad, vec_clampf(lift, 0, WINDSOCK_HANG_RAD),
                                     WINDSOCK_LIFT, dt_s);
    return band;
}
