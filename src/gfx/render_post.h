#ifndef NN_RENDER_POST_H
#define NN_RENDER_POST_H

#include "nn3d/render.h"

/* Build the engine-owned output pass and query float renderability once per context. */
render_status_t render_output_init(renderer_t *renderer);

/* Build both bloom programs on a requested float-capable draw or explicit prewarm. */
render_status_t render_prepare_bloom(renderer_t *renderer);

/* Redirects scene colour to a texture of the viewport size. Saves the destination
 * for presentation. On failure the original draw framebuffer remains bound. */
render_status_t render_target_begin(renderer_t *renderer, int32_t *out_destination,
                                    const render_pass_t *pass, bool planar);

/* Present to the saved destination, optionally through the caller's display-space effect. */
void render_post_present(renderer_t *renderer, const render_pass_t *pass,
                         int32_t destination);

/* Draw the fullscreen triangle with the selected program already active. */
void render_post_draw_triangle(renderer_t *renderer, const render_post_t *post,
                                uint32_t texture);

/* Releases the programs, timers and targets owned by the stage chain. */
void render_output_deinit(renderer_t *renderer);

#endif /* NN_RENDER_POST_H */
