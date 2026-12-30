#ifndef NN_RENDER_TEMPORAL_H
#define NN_RENDER_TEMPORAL_H

#include "nn3d/render.h"

/* Lazily compile the optional linear-space resolve. */
render_status_t render_temporal_init(render_temporal_t *state, bool vectors);

/* Remember the unjittered clip transform. Jitter only the main colour pass. */
mat4_t render_temporal_project(renderer_t *renderer, const render_pass_t *pass, mat4_t view,
                               mat4_t projection);

/* Resolve colour to a different target from the sampled history. */
uint32_t render_temporal_draw(renderer_t *renderer, uint32_t source);

#endif /* NN_RENDER_TEMPORAL_H */
