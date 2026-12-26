/* windsock.c: segmented cloth that trails its mount's motion without driving physics. */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#include "nn3d/windsock.h"

static const float WINDSOCK_HALF = 0.5f;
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

/* True for a finite value above zero. */
static bool windsock_is_positive(float value);

/* True for a finite value of zero or more. */
static bool windsock_is_nonnegative(float value);

/* Check one spring's frequency and damping. */
static bool windsock_is_spring(ease_spring_tuning_t tuning);

/* Check the band count and every dimension. */
static bool windsock_is_shape(const windsock_cfg_t *cfg);

/* Check the speeds, angles, times and springs. */
static bool windsock_is_response(const windsock_cfg_t *cfg);

/* Sample a live gust, playing the curve forward then backward. */
static vec3_t windsock_gust_airflow(const windsock_t *windsock);

/* Map horizontal speed to lift with a gentle start and a flat maximum. */
static float windsock_pressure(const windsock_cfg_t *cfg, vec3_t wind);

/* Turn a band toward the airflow, holding its last heading in still air. */
static windsock_band_t windsock_turn(const windsock_cfg_t *cfg, windsock_band_t band, vec3_t wind,
                                     float dt_s);

windsock_status_t windsock_init(windsock_t *windsock, const windsock_cfg_t *cfg)
{
    if (!windsock || !cfg || !windsock_is_shape(cfg) || !windsock_is_response(cfg))
        return WINDSOCK_ERR_ARG;
    *windsock = (windsock_t){.cfg = *cfg};
    return WINDSOCK_OK;
}

void windsock_reset(windsock_t *windsock)
{
    if (windsock)
        *windsock = (windsock_t){.cfg = windsock->cfg};
}

void windsock_gust(windsock_t *windsock)
{
    if (!windsock)
        return;
    windsock->gust = windsock->gust % EASE_COUNT + 1;
    windsock->remaining_s = windsock->cfg.gust_s;
}

const char *windsock_label(const windsock_t *windsock)
{
    if (!windsock || windsock->remaining_s <= 0 || !windsock->gust ||
        windsock->gust > EASE_COUNT)
        return NULL;
    return WINDSOCK_CURVES[windsock->gust - 1];
}

vec3_t windsock_airflow(mat4_t mount, vec3_t velocity_mps, vec3_t wind_mps)
{
    vec3_t air = vec_sub(wind_mps, velocity_mps);
    return vec_make(vec_dot(air, mat_right(mount)), vec_dot(air, mat_up_axis(mount)),
                    -vec_dot(air, mat_forward(mount)));
}

windsock_status_t windsock_step(windsock_t *windsock, vec3_t airflow_mps, float dt_s)
{
    if (!windsock || !windsock->cfg.bands || !isfinite(dt_s) || !isfinite(airflow_mps.x) ||
        !isfinite(airflow_mps.y) || !isfinite(airflow_mps.z))
        return WINDSOCK_ERR_ARG;
    if (dt_s <= 0)
        return WINDSOCK_OK;
    const windsock_cfg_t *cfg = &windsock->cfg;
    if (windsock->remaining_s > 0) {
        windsock->remaining_s = fmaxf(0, windsock->remaining_s - dt_s);
        airflow_mps = vec_add(airflow_mps, windsock_gust_airflow(windsock));
    }
    vec3_t wind = ease_damp_vec(windsock->wind_mps, airflow_mps, cfg->filter_s, dt_s);
    windsock->wind_mps = wind;
    windsock->tail_mps = ease_spring_vec(windsock->tail_mps, wind, cfg->trail, dt_s);
    float pressure = windsock_pressure(cfg, wind);
    windsock->fullness = ease_damp(windsock->fullness, pressure, cfg->fill_s, dt_s);
    windsock->extension = ease_spring(windsock->extension, pressure, cfg->stretch, dt_s);

    /* A change of direction reaches the loose end later than the mouth. */
    vec3_t lag = vec_sub(windsock->tail_mps.value, wind);
    for (size_t i = 0; i < cfg->bands; i++) {
        float fraction = i ? (float)i / (float)(cfg->bands - 1) : 0;
        vec3_t local = vec_add(wind, vec_scale(lag, fraction));
        windsock->bands[i] = windsock_turn(cfg, windsock->bands[i], local, dt_s);
    }
    return WINDSOCK_OK;
}

windsock_pose_t windsock_pose(const windsock_t *windsock, vec3_t tip)
{
    windsock_pose_t pose = {0};
    if (!windsock)
        return pose;
    const windsock_cfg_t *cfg = &windsock->cfg;
    float length = cfg->length_m + cfg->stretch_m * windsock->extension.value;
    float thickness = cfg->flat + (1 - cfg->flat) * windsock->fullness;
    for (size_t i = 0; i < cfg->bands; i++) {
        windsock_band_t band = windsock->bands[i];
        vec3_t angles = vec_make(cfg->hang_rad - band.lift_rad.value, band.yaw_rad, 0);
        quat_t rotation = quat_from_euler(angles);
        vec3_t span = vec_scale(mat_forward(quat_matrix(rotation)), -length);
        float width_m = cfg->width_m[i];
        pose.bands[i] = (windsock_transform_t){
            .position = vec_add(tip, vec_scale(span, WINDSOCK_HALF)), .rotation = rotation,
            .scale = vec_make(width_m, width_m * thickness, length)
        };
        tip = vec_add(tip, span);
    }
    return pose;
}

static bool windsock_is_positive(float value)
{
    return isfinite(value) && value > 0;
}

static bool windsock_is_nonnegative(float value)
{
    return isfinite(value) && value >= 0;
}

static bool windsock_is_spring(ease_spring_tuning_t tuning)
{
    return windsock_is_positive(tuning.frequency_hz) &&
           windsock_is_nonnegative(tuning.damping_ratio);
}

static bool windsock_is_shape(const windsock_cfg_t *cfg)
{
    assert(cfg);
    if (!cfg->bands || cfg->bands > WINDSOCK_MAX_BANDS)
        return false;
    for (size_t i = 0; i < cfg->bands; i++) {
        if (!windsock_is_positive(cfg->width_m[i]))
            return false;
    }
    return windsock_is_positive(cfg->length_m) && windsock_is_nonnegative(cfg->stretch_m) &&
           windsock_is_positive(cfg->flat) && cfg->flat <= 1;
}

static bool windsock_is_response(const windsock_cfg_t *cfg)
{
    assert(cfg);
    bool angles = windsock_is_nonnegative(cfg->hang_rad) &&
                  windsock_is_nonnegative(cfg->lift_rad) && cfg->lift_rad <= cfg->hang_rad &&
                  windsock_is_nonnegative(cfg->climb_rad_per_mps);
    bool times = windsock_is_nonnegative(cfg->filter_s) && windsock_is_nonnegative(cfg->turn_s) &&
                 windsock_is_nonnegative(cfg->fill_s) && windsock_is_positive(cfg->gust_s);
    bool speeds = windsock_is_positive(cfg->full_mps) &&
                  windsock_is_nonnegative(cfg->turn_min_mps) && isfinite(cfg->gust_mps.x) &&
                  isfinite(cfg->gust_mps.y) && isfinite(cfg->gust_mps.z);
    return angles && times && speeds && windsock_is_spring(cfg->trail) &&
           windsock_is_spring(cfg->lift) && windsock_is_spring(cfg->stretch);
}

static vec3_t windsock_gust_airflow(const windsock_t *windsock)
{
    assert(windsock && windsock->gust > 0 && windsock->gust <= EASE_COUNT);
    float whole_s = windsock->cfg.gust_s;
    float elapsed_s = whole_s - windsock->remaining_s;
    float phase = fminf(elapsed_s, windsock->remaining_s) / (whole_s * WINDSOCK_HALF);
    float strength = ease_eval((ease_kind_t)(windsock->gust - 1), phase);
    return vec_scale(windsock->cfg.gust_mps, strength);
}

static float windsock_pressure(const windsock_cfg_t *cfg, vec3_t wind)
{
    assert(cfg);
    return ease_eval(EASE_SMOOTHSTEP, hypotf(wind.x, wind.z) / cfg->full_mps);
}

static windsock_band_t windsock_turn(const windsock_cfg_t *cfg, windsock_band_t band, vec3_t wind,
                                     float dt_s)
{
    assert(cfg && dt_s > 0);
    if (hypotf(wind.x, wind.z) > cfg->turn_min_mps) {
        float yaw = atan2f(wind.x, wind.z);
        band.yaw_rad = ease_damp_angle(band.yaw_rad, yaw, cfg->turn_s, dt_s);
    }
    float lift = cfg->lift_rad * windsock_pressure(cfg, wind) + wind.y * cfg->climb_rad_per_mps;
    band.lift_rad = ease_spring_angle(band.lift_rad, vec_clampf(lift, 0, cfg->hang_rad),
                                      cfg->lift, dt_s);
    return band;
}
