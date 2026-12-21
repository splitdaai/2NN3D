#ifndef SPACESHIP_COURSE_H
#define SPACESHIP_COURSE_H

#include "nn3d/scene.h"
#include "route.h"
#include "wind.h"

typedef struct {
    mesh_t hull;
    mesh_t rail;
    texture_t white;
    spaceship_route_t route;
    windsock_t wind;
    size_t ship;
    size_t bands[WINDSOCK_BANDS];
} spaceship_course_t;

/* Load the route and upload shared geometry. Deinit the zeroed course even on failure. */
bool spaceship_course_init(spaceship_course_t *course);

/* Populate a fresh scene using the retained resources. Replaces all node indices. */
bool spaceship_course_place(spaceship_course_t *course, scene_t *scene);

/* Update the three connected bands in the moving ship's local space. */
bool spaceship_course_wind(const spaceship_course_t *course, scene_t *scene);

/* Release uploaded geometry and its shared texture before the window closes. */
void spaceship_course_deinit(spaceship_course_t *course);

#endif
