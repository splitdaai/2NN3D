#ifndef NN_RENDER_PLANAR_H
#define NN_RENDER_PLANAR_H

#include "nn3d/render.h"

/* Main collection starts a frame. Only a collected reflected view contributes requests. */
render_status_t render_collect_view(renderer_t *renderer, const scene_t *scene,
                                    draw_view_t view, bool reflected);

/* Fingerprint the validated reflected queue, shared shadow casters and lighting.
 * Borrowed resource content that cannot be inspected uses the caller's revision. */
uint64_t render_planar_content(const renderer_t *renderer, const render_pass_t *pass);

#endif /* NN_RENDER_PLANAR_H */
