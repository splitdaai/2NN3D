/* Configure the tail cloth response to airflow at the hull mount. */

#include "wind.h"

const windsock_cfg_t SHIP_CLOTH = {
    .bands = WINDSOCK_BANDS, .width_m = {0.22f, 0.17f, 0.12f},
    .length_m = 0.18f, .stretch_m = 0.09f, .flat = 0.45f,
    .full_mps = 6, .turn_min_mps = 0.15f, .hang_rad = 1.18f,
    .lift_rad = 1.04f, .climb_rad_per_mps = 0.08f,
    .filter_s = 0.045f, .turn_s = 0.06f, .fill_s = 0.12f,
    .trail = {.frequency_hz = 2.6f, .damping_ratio = 0.82f},
    .lift = {.frequency_hz = 3.2f, .damping_ratio = 0.74f},
    .stretch = {.frequency_hz = 2.4f, .damping_ratio = 0.65f},
    .gust_mps = {5, 0, 0}, .gust_s = 2.4f
};

bool spaceship_wind(windsock_t *wind, const flight_state_t *state, float dt_s)
{
    mat4_t mount = quat_matrix(flight_rotation(state));
    vec3_t airflow = windsock_airflow(mount, flight_velocity(state), (vec3_t){0});
    return windsock_step(wind, airflow, dt_s) == WINDSOCK_OK;
}
