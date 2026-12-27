/* Exercise the flight bindings and fixed clock used by Spaceship. */
#include <stdio.h>

#include "pilot.h"

int main(void)
{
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
        if (!spaceship_latch(&flight, &input, frame_s) ||
            timestep_advance(&clock, &steps, frame_s) != TIMESTEP_OK || steps != frame % 2)
            return 1;
        if (steps && !spaceship_tick(&pilot, &flight, &course, SHIP_CLOCK.step_s))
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
