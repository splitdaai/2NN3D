#ifndef SPACESHIP_COURSE_H
#define SPACESHIP_COURSE_H

#include "nn3d/depth.h"
#include "nn3d/draw_queue.h"
#include "nn3d/render.h"
#include "nn3d/scene.h"
#include "route.h"
#include "wind.h"

typedef struct {
#ifndef NN3D_COMPILED_ASSETS
    render_parts_t airframe;
#endif
    mesh_t hull; /* Borrowed from airframe in source builds. */
    depth_pyramid_t *depth; /* Optional, borrowed from the game. */
    mesh_t rail;
    mesh_t gate;
    scene_material_t gate_material;
    texture_t white;
    spaceship_route_t route;
    windsock_t wind;
    size_t ship;
    size_t bands[WINDSOCK_BANDS];
    bool lacquer;
} spaceship_course_t;

/* Load the course. Optionally copy the first hull face before releasing the CPU mesh.
 * Deinit the zeroed course even on failure. */
bool spaceship_course_init(spaceship_course_t *course, draw_occluder_t *face);

/* Populate a fresh scene using the retained resources. Replaces all node indices. */
bool spaceship_course_place(spaceship_course_t *course, scene_t *scene);

/* Add two moving rows of approach markers to each gate in the populated scene. */
bool spaceship_course_beacons(const spaceship_course_t *course, scene_t *scene);

/* Release uploaded geometry and its shared texture before the window closes. */
void spaceship_course_deinit(spaceship_course_t *course);

#endif
