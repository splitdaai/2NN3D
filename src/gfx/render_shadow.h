#ifndef NN_RENDER_SHADOW_H
#define NN_RENDER_SHADOW_H

#include "nn3d/render.h"

/* Mask of depth tiles to clear and redraw, after projection and caster selection.
 * Commits the new CPU history. Invalidate its revision if the draw cannot proceed. */
uint32_t render_shadow_tiles(renderer_t *renderer, const render_pass_t *pass);

/* Fixed volumes clip on all six planes. Fitted slices accept distant up-light casters. */
bool render_shadow_visible(mat4_t clip, float radius_m, bool fitted);

/* Conservatively bound a posed local sphere in one orthographic tile.
 * Uncertain projections cover the whole tile. */
render_shadow_region_t render_shadow_bounds(mat4_t clip, float radius_m, int32_t side);

/* Renders occupied casters to a depth map. Disabled passes allocate nothing.
 * Borrows validated arguments. Restores framebuffer bindings and leaves
 * the completed map on the shared shadow texture unit. */
render_status_t render_shadow_map(renderer_t *renderer, const render_pass_t *pass);

/* Resolve receiver locations once for a linked mesh or instance program. */
void render_shadow_cache(render_receiver_t *receiver, shader_t shader);

/* Bind a live renderer's shadow data to the active receiver, excluding its clip matrix. */
void render_shadow_bind(const renderer_t *renderer, const render_receiver_t *receiver,
                        shadow_cfg_t cfg);

/* Releases both owned GL names. Accepts a zeroed renderer. */
void render_shadow_deinit(renderer_t *renderer);

#endif /* NN_RENDER_SHADOW_H */
