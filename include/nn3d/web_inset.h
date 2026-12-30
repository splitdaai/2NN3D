#ifndef NN_WEB_INSET_H
#define NN_WEB_INSET_H

#include <stdint.h>

#include "nn3d/web_instances.h"

/* Position in drawable pixels from the bottom left. No scaling or clipping. */
typedef struct {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} web_inset_rect_t;

typedef enum {
    WEB_INSET_OK = 0,
    WEB_INSET_ERR_ARG,
    WEB_INSET_ERR_HOST,
    WEB_INSET_ERR_DRAW
} web_inset_status_t;

/* Emscripten only. The mesh and its buffers must outlive the inset, including
 * any change from WebGL to WebGPU or back. One browser device per module. */
typedef struct {
    const mesh_cpu_t *mesh;
    size_t count;
    web_instances_t *batch;
    int32_t backend;
} web_inset_t;

/* Borrow a fixed mesh and record count. Use a zeroed owner with a current
 * WebGL 2 context. A WebGPU request starts asynchronously over a live GL view.
 * Invalid arguments or an unavailable host leave the owner unchanged. */
web_inset_status_t web_inset_init(web_inset_t *inset, const mesh_cpu_t *mesh,
                                  size_t count, bool request_gpu);

/* Draw one opaque view into the single-sample game canvas after render_draw.
 * Borrow count records for this call. An invalid rectangle or failed submission
 * leaves the game image untouched. Restores the canvas viewport. */
web_inset_status_t web_inset_draw(web_inset_t *inset, web_inset_rect_t rect,
                                  const web_instances_view_t *view, const instance_t *items);

/* Release before destroying the current context. Safe on NULL or an empty owner. */
void web_inset_deinit(web_inset_t *inset);

#endif /* NN_WEB_INSET_H */
