#ifndef NN_RENDER_MATERIAL_H
#define NN_RENDER_MATERIAL_H

#include "render_day.h"
#include "render_metrics.h"

/* One validated view. uploaded == SIZE_MAX means no selection has been sent.
 * Otherwise indices[0, uploaded) match u_local in order for this view only.
 * Blended entries form the queue's final run. Its first visible entry enables blending. */
typedef struct {
    const render_pass_t *pass;
    const render_mesh_program_t *mesh;
    render_bindings_t bindings;
    const draw_entry_t *previous; /* Last visible mesh submitted in this view, initially NULL. */
    const planar_surface_t *surface;
    mat4_t projection;
    mat4_t clip; /* Exact model-to-clip matrix uploaded for the previous entry. */
    bool capturing;
    bool blending;
    size_t uploaded;
    size_t indices[LIGHTS_PER_DRAW];
} render_mesh_batch_t;

/* Caches locations in a linked variant of the mesh shader. */
void render_cache_mesh(render_mesh_program_t *mesh);

/* Bind one receiver program with the current view's light weights, maps and sky. */
void render_bind_surfaces(renderer_t *renderer, const render_mesh_batch_t *batch,
                          const render_day_view_t *day);

/* Send the material and its optional maps to the active program. */
void render_apply_material(renderer_t *renderer, const render_mesh_batch_t *batch,
                           const scene_material_t *material);

/* Fill three vec4 rows from a validated, borrowed point or spot light. */
void render_pack_light(float *out_data, const light_t *light);

/* Select emitters for the posed mesh bound or world-space prop cell. */
void render_upload_lights(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t world,
                          float radius_m);

#endif /* NN_RENDER_MATERIAL_H */
