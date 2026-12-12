#ifndef NN_RENDER_SHADOW_H
#define NN_RENDER_SHADOW_H

#include "nn3d/render.h"
render_status_t render_shadow_target(renderer_t *renderer);

/* Renders occupied casters to a depth map. Disabled passes allocate nothing.
 * Borrows validated arguments. Restores the caller's framebuffer bindings. */
render_status_t render_shadow_map(renderer_t *renderer, const render_pass_t *pass);

/* Binds the receiver uniforms on the active mesh program. Renderer must be live. */
void render_shadow_bind(renderer_t *renderer, shadow_cfg_t cfg);

/* Releases both owned GL names. Accepts a zeroed renderer. */
void render_shadow_deinit(renderer_t *renderer);

#endif /* NN_RENDER_SHADOW_H */
