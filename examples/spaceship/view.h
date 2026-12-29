#ifndef SPACESHIP_VIEW_H
#define SPACESHIP_VIEW_H

#include "course.h"
#include "nn3d/camera.h"

/* Keep the camera and the graph used for drawing separate from the fixed-step poses. */
typedef struct {
    scene_t scene;
    scene_t display;
    camera_t camera;
    float previous_speed_mps;
    bool consumed_look;
    quat_t look_start;
} spaceship_view_t;

/* Bind the chase camera to a fresh scene before placing the course. */
bool spaceship_view_init(spaceship_view_t *view);

/* Start both endpoints at the launch or restored pose, including the tail. */
bool spaceship_view_snap(spaceship_view_t *view, const spaceship_course_t *course,
                         const spaceship_pilot_t *pilot);

/* Save the previous poses and advance the ship and its tail by one fixed step. */
bool spaceship_view_step(spaceship_view_t *view, spaceship_course_t *course,
                         spaceship_pilot_t *pilot, flight_t *controller);

/* Optional pending look is borrowed only during presentation. */
typedef struct {
    const flight_t *controller;
    float alpha;
} spaceship_frame_t;

/* Interpolate the graph and place the chase camera relative to the displayed ship. */
bool spaceship_view_present(spaceship_view_t *view, const spaceship_course_t *course,
                            const spaceship_pilot_t *pilot, spaceship_frame_t frame);

#endif
