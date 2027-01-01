#ifndef SPACESHIP_COURSE_H
#define SPACESHIP_COURSE_H

#include "nn3d/depth.h"
#include "nn3d/draw_queue.h"
#include "nn3d/render.h"
#include "nn3d/scene.h"
#include "route.h"
#include "wind.h"

typedef enum {
    SHIP_COURSE_OK = 0,
    SHIP_COURSE_ERR_ARG,
    SHIP_COURSE_ERR_PATH,
    SHIP_COURSE_ERR_ROUTE,
    SHIP_COURSE_ERR_TEXTURE,
    SHIP_COURSE_ERR_MESH,
    SHIP_COURSE_ERR_HULL,
    SHIP_COURSE_ERR_FACE,
    SHIP_COURSE_ERR_DEPTH_CAPTURE,
    SHIP_COURSE_ERR_DEPTH_BIND,
    SHIP_COURSE_ERR_GATE,
    SHIP_COURSE_ERR_UPLOAD,
    SHIP_COURSE_ERR_WIND,
    SHIP_COURSE_ERR_NODE,
    SHIP_COURSE_ERR_DRAWABLE,
    SHIP_COURSE_ERR_TRANSFORM,
    SHIP_COURSE_ERR_MATERIAL,
    SHIP_COURSE_ERR_BEACON
} ship_course_status_t;

typedef struct {
    render_parts_t airframe;
    mesh_t hull; /* Borrowed from airframe across flight resets. */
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

/* Load a zeroed caller-owned course, optionally copying the first hull face.
 * Deinit the course even after an asset or upload error. */
ship_course_status_t spaceship_course_init(spaceship_course_t *course, draw_occluder_t *face);

/* Populate the borrowed scene with the required course. Report wind or node setup errors. */
ship_course_status_t spaceship_course_place(spaceship_course_t *course, scene_t *scene);

/* Add approach markers to a populated scene. Require both pointers.
 * Report failures creating the node or setting up repeated geometry. */
ship_course_status_t spaceship_course_beacons(const spaceship_course_t *course,
                                             scene_t *scene);

/* Release uploaded geometry and its shared texture before the window closes. */
void spaceship_course_deinit(spaceship_course_t *course);

#endif
