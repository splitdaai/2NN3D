#ifndef SPACESHIP_SIGNAL_COLORS_H
#define SPACESHIP_SIGNAL_COLORS_H

#include "course.h"
#include "nn3d/render.h"
#include "pilot.h"

typedef struct {
    render_tints_t tints;
    render_batch_t batch;
    instance_cell_t cells[SPACESHIP_GATE_COUNT];
    scene_point_t origin;
    size_t active;
    float speed_mps;
} spaceship_signals_t;

/* Attach the gate markers for one frame. Start zeroed and release tints on context loss. */
bool spaceship_signals_bind(spaceship_signals_t *signals, const spaceship_course_t *course,
                            const spaceship_pilot_t *pilot, render_pass_t *pass);

/* Verify the scripted acceleration submits exactly one colour each frame after setup. */
bool spaceship_signals_check(const spaceship_signals_t *signals, size_t frames);

#endif
