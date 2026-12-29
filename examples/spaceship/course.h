#ifndef SPACESHIP_COURSE_H
#define SPACESHIP_COURSE_H

#include "nn3d/render.h"
#include "nn3d/scene.h"
#include "route.h"
#include "wind.h"

typedef struct {
#ifndef NN3D_COMPILED_ASSETS
    render_parts_t airframe;
#endif
    mesh_t hull; /* Borrowed from airframe in source builds. */
    mesh_t rail;
    mesh_t gate;
    scene_material_t gate_material;
    texture_t white;
    spaceship_route_t route;
    windsock_t wind;
    size_t ship;
    size_t bands[WINDSOCK_BANDS];
} spaceship_course_t;

/* Load the route and upload shared geometry. Deinit the zeroed course even on failure. */
bool spaceship_course_init(spaceship_course_t *course);

/* Load the first hull part for drawing or occlusion. Release it with mesh_cpu_deinit. */
bool spaceship_course_body(mesh_cpu_t *body);

/* Populate a fresh scene using the retained resources. Replaces all node indices. */
bool spaceship_course_place(spaceship_course_t *course, scene_t *scene);

/* Release uploaded geometry and its shared texture before the window closes. */
void spaceship_course_deinit(spaceship_course_t *course);

#endif
