/* Check airflow at the actual mount in forward, banked and reversing flight. */
#include "wind.h"

int main(void)
{
    windsock_t wind;
    flight_state_t state = {.motion = {.speed_mps = 30, .yaw_rad = 0.7f}, .roll_rad = 0.5f};
    if (windsock_init(&wind, &SHIP_CLOTH) != WINDSOCK_OK)
        return 1;
    vec3_t anchor = vec_make(0, 1, 1);
    windsock_pose_t rest = windsock_pose(&wind, anchor);
    for (size_t i = 0; i < 120; ++i) {
        if (!spaceship_wind(&wind, &state, 1.0f / 120))
            return 1;
    }
    windsock_pose_t full = windsock_pose(&wind, anchor);
    size_t tip = WINDSOCK_BANDS - 1;
    if (full.bands[tip].position.z <= rest.bands[tip].position.z || wind.fullness < 0.9f)
        return 1;
    state.motion.speed_mps = -12;
    windsock_gust(&wind);
    if (!windsock_label(&wind))
        return 1;
    for (size_t i = 0; i < 360; ++i) {
        if (!spaceship_wind(&wind, &state, 1.0f / 120))
            return 1;
    }
    windsock_pose_t back = windsock_pose(&wind, anchor);
    return !windsock_label(&wind) && back.bands[tip].position.z < anchor.z ? 0 : 1;
}
