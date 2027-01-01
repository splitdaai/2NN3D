#ifndef SPACESHIP_VIEW_H
#define SPACESHIP_VIEW_H

#include "course.h"
#include "nn3d/camera.h"

typedef enum {
    VIEW_OK = 0,
    VIEW_ERR_ARG,
    VIEW_ERR_SCENE,
    VIEW_ERR_CAMERA,
    VIEW_ERR_SNAPSHOT,
    VIEW_ERR_PILOT,
    VIEW_ERR_WIND,
    VIEW_ERR_HULL,
    VIEW_ERR_BAND,
    VIEW_ERR_INTERPOLATION
} view_status_t;

/* Keep the camera and the graph used for drawing separate from the fixed-step poses. */
typedef struct {
    scene_t scene;
    scene_t display;
    camera_t camera;
    float previous_speed_mps;
    flight_look_t look;
} spaceship_view_t;

/* Initialize a required caller-owned view. Report scene or camera failures. */
view_status_t spaceship_view_init(spaceship_view_t *view);

/* Snap both endpoints to the borrowed pilot. Require all pointers.
 * Report a bad ship, tail or snapshot. */
view_status_t spaceship_view_snap(spaceship_view_t *view, const spaceship_course_t *course,
                                  const spaceship_pilot_t *pilot);

/* Advance the borrowed flight by one step. Require all pointers.
 * Report a snapshot, pilot, wind or pose failure. */
view_status_t spaceship_view_step(spaceship_view_t *view, spaceship_course_t *course,
                                  spaceship_pilot_t *pilot, flight_t *controller);

/* Borrow the flight controller during presentation to show look between steps. */
typedef struct {
    const flight_t *controller;
    float alpha;
} spaceship_frame_t;

/* Present a borrowed pilot. Only the frame controller may be NULL.
 * Report interpolation, hull or camera failure. */
view_status_t spaceship_view_present(spaceship_view_t *view, const spaceship_course_t *course,
                                     const spaceship_pilot_t *pilot, spaceship_frame_t frame);

#endif
