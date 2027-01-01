#ifndef NN_DEPTH_H
#define NN_DEPTH_H

#include "nn3d/draw_queue.h"

enum {
    DEPTH_SIDE = 64,
    DEPTH_CELLS = (4 * DEPTH_SIDE * DEPTH_SIDE - 1) / 3,
    DEPTH_SOURCES = 4,
    DEPTH_FACES = 32,
    DEPTH_CORNERS = DEPTH_FACES * MESH_TRIANGLE_CORNERS
};

/* One immutable upload. Capture the node reference after placement. Zero disables a slot. */
typedef struct {
    nn_ref_t node;
    mesh_t mesh;
    vec3_t points[DEPTH_CORNERS];
    size_t count;
} depth_source_t;

/* Zero-initialize outside the draw loop. The last two fields are scratch for one view.
 * Each parent holds the farthest child depth. One uncovered child leaves the parent open. */
typedef struct {
    depth_source_t sources[DEPTH_SOURCES];
    float cells[DEPTH_CELLS];
    size_t hidden;
} depth_pyramid_t;

typedef struct {
    mat4_t clip;
    int32_t width_px;
    int32_t height_px;
} depth_view_t;

/* Copy up to DEPTH_FACES triangles from the required original CPU upload in index order.
 * Invalid storage, counts, selected indices or positions return DRAW_ERR_ARG. On success
 * bind out->node with scene_capture_ref. Recapture before reusing any device names. */
draw_status_t depth_capture(depth_source_t *out, mesh_t mesh, const mesh_cpu_t *cpu);

/* As depth_capture for parts appended in order without transforms. The borrowed
 * parts must cover the entire upload. Each part keeps its own local indices. */
draw_status_t depth_capture_parts(depth_source_t *out, mesh_t mesh, const mesh_cpu_t *parts,
                                  size_t count);

/* Rebuild from the freshly collected queue for this scene. Pass the final unclipped main
 * camera including jitter, in scene pixels. Hiding a draw clears the queue recording so
 * the next collection restores visibility. A missing argument, invalid viewport or uncertain
 * coverage leaves draws in place. No allocation or readback. */
void depth_filter(depth_pyramid_t *pyramid, draw_queue_t *queue, const scene_t *scene,
                  depth_view_t view);

#endif /* NN_DEPTH_H */
