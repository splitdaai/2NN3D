#ifndef NN_RENDER_FORWARD_H
#define NN_RENDER_FORWARD_H

#include "nn3d/render.h"

/* Reserve the atlas on first use. Empty or oversized lists use ordinary selection.
 * Both arguments are required. Only the sampled pass may be modified. */
render_status_t render_forward_prepare(renderer_t *renderer, render_pass_t *sampled);

/* Upload the atlas for one colour pass using its actual world-to-clip transform.
 * Requires a successfully prepared renderer and a validated list. */
void render_forward_upload(renderer_t *renderer, light_list_t list, mat4_t clip);

/* Route a live receiver to the atlas or its ordinary local-light uniforms.
 * All arguments must reference the current view. */
void render_forward_bind(const renderer_t *renderer, const render_mesh_program_t *mesh,
                         const render_pass_t *pass);

/* Release optional atlas resources on a live renderer with its context current. */
void render_forward_deinit(renderer_t *renderer);

#endif
