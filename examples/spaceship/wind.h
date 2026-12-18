#ifndef SPACESHIP_WIND_H
#define SPACESHIP_WIND_H

#include <stddef.h>

#include "nn3d/ease.h"
#include "nn3d/quat.h"
#include "pilot.h"

enum { WINDSOCK_BANDS = 3 };

/* Each band pivots from the end of the preceding band. */
typedef struct {
    float yaw_rad;
    ease_spring_t lift_rad;
} windsock_band_t;

/* Zero is the hanging pose. All motion is relative to the ship. */
typedef struct {
    vec3_t wind_mps;
    ease_spring_vec_t tail_mps;
    float fullness;
    ease_spring_t extension;
    windsock_band_t bands[WINDSOCK_BANDS];
    size_t gust; /* Zero before the first preview, then 1 through EASE_COUNT. */
    float remaining_s;
} windsock_t;

typedef struct {
    vec3_t position;
    quat_t rotation;
    vec3_t scale;
} windsock_transform_t;

typedef struct {
    windsock_transform_t bands[WINDSOCK_BANDS];
} windsock_pose_t;

/* Starts a crosswind with the next easing curve, wrapping after the last one. */
windsock_t windsock_gust(windsock_t state);

/* Borrows the state. Returns the active curve's static label or NULL for no state or gust. */
const char *windsock_label(const windsock_t *state);

/* Advances the cloth by one fixed step in local airflow. Nonpositive time holds the pose. */
windsock_t windsock_step(windsock_t state, vec3_t airflow_mps, float dt_s);

/* Project the flight velocity into local airflow and advance the three bands. */
windsock_t windsock_flight(windsock_t state, const spaceship_pilot_t *pilot, float elapsed_s);

/* Builds contiguous band transforms from an anchor in ship space. */
windsock_pose_t windsock_pose(windsock_t state, vec3_t tip);

#endif /* SPACESHIP_WIND_H */
