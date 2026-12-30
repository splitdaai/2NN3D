#ifndef NN_WEB_INSTANCES_H
#define NN_WEB_INSTANCES_H

#include "nn3d/mesh.h"
#include "nn3d/scatter.h"

enum { WEB_MAX_INSTANCES = 262144 };
enum { WEB_INSTANCES_MAX_BATCHES = 1024 };

/* Emscripten only. One resident opaque, white-albedo batch. Use a
 * dedicated canvas and attachInstanceDevice before creating batches. */
typedef struct web_instances web_instances_t;

typedef struct {
    mat4_t view_proj; /* Standard engine clip space, including depth in [-w, w]. */
    vec3_t clear;
    float ambient;
    vec3_t light_dir;
    float sun_intensity;
    vec3_t sun_color;
} web_instances_view_t;

/* Copy a validated triangle mesh and 1 to 262144 positive-scale records.
 * Returns NULL on invalid data, unavailable host or synchronous upload failure. */
web_instances_t *web_instances_create(const mesh_cpu_t *mesh, const instance_t *items,
                                      size_t count);

/* Replace a nonempty contiguous range between draws. Invalid ranges leave data intact. */
bool web_instances_update(web_instances_t *batch, size_t first, const instance_t *items,
                          size_t count);

/* Clear the host canvas and submit one opaque pass. Returns false on invalid input
 * or a reported device loss. GPU completion and device errors are asynchronous. */
bool web_instances_draw(web_instances_t *batch, const web_instances_view_t *view);

/* Borrow 1 to WEB_INSTANCES_MAX_BATCHES live batches from the same device for one pass.
 * Clear once, sharing depth. At equal depth the later batch wins. Invalid arguments
 * reject the entire pass before clearing. As with draw, device errors are asynchronous. */
bool web_instances_draw_many(web_instances_t *const *batches, size_t count,
                             const web_instances_view_t *view);

/* Release before closing the device. Safe with NULL. */
void web_instances_destroy(web_instances_t *batch);

#endif /* NN_WEB_INSTANCES_H */
