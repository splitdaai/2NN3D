#ifndef SPACESHIP_SCENARIO_H
#define SPACESHIP_SCENARIO_H

#include "course.h"
#include "nn3d/render.h"

enum { SCENARIO_RESET_FRAME = 20 };

typedef enum {
    SCENARIO_SMOKE = 0,
    SCENARIO_FLIGHT,
    SCENARIO_MULTIPLAYER,
    SCENARIO_REWIND
} scenario_t;

/* Select a native regression. Leave the default smoke mode unchanged on failure. */
bool scenario_select(scenario_t *mode, const char *option);

/* Supply the input for the flight manoeuvre before the ordinary thrust check. */
void scenario_input(scenario_t mode, size_t frame, input_t *input);

/* Run the network or rewind simulation and supply its final ship poses for rendering. */
bool scenario_simulate(scenario_t mode, spaceship_pilot_t *pilot, const spaceship_course_t *course,
                       scene_t *scene);

/* Check the actual rendered scene, including the chase camera and tail after reset. */
bool scenario_check(size_t frame, const spaceship_pilot_t *pilot, const spaceship_course_t *course,
                    const render_pass_t *pass);

#endif
