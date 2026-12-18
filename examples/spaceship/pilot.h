#ifndef SPACESHIP_PILOT_H
#define SPACESHIP_PILOT_H

#include "nn3d/input.h"
#include "nn3d/vec.h"

enum { SPACESHIP_GATE_COUNT = 6, SPACESHIP_PILOT_HZ = 120 };
#define SPACESHIP_GATE_RADIUS_M 9.0f
#define SPACESHIP_EDGE_M 1800.0f
#define SPACESHIP_LOW_M 8.0f
#define SPACESHIP_HIGH_M 1250.0f

typedef struct {
    vec3_t position;
    vec3_t eye;
    vec3_t target;
    /* Positive yaw looks to the right. Forward at rest is -Z. */
    float yaw_rad;
    float pitch_rad;
    float roll_rad;
    float speed_mps;
    float vertical_mps;
    float elapsed_s;
    float finish_s;
    size_t gate;
    bool boost;
    bool wide;
} spaceship_pilot_t;

typedef struct {
    float turn;
    float tilt;
    float thrust;
    bool brake;
} spaceship_axes_t;

/* Borrow the buttons and mouse for one step alongside the normalized controller axes. */
typedef struct {
    const input_t *input;
    spaceship_axes_t axes;
} spaceship_controls_t;

/* Restore the original flight demo's launch pose and clear course progress. */
void spaceship_pilot_reset(spaceship_pilot_t *pilot);

/* Advance one frame. Axes are normalized; gates are XY discs in course order. */
void spaceship_pilot_step(spaceship_pilot_t *pilot, spaceship_controls_t controls,
                          const vec3_t gates[SPACESHIP_GATE_COUNT], float elapsed_s);

#endif
