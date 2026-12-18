#ifndef NN_RENDER_PLANAR_H
#define NN_RENDER_PLANAR_H

#include "nn3d/render.h"

/* Fingerprint the validated reflected queue, shared shadow casters and lighting.
 * Borrowed resource content that cannot be inspected uses the caller's revision. */
uint64_t render_planar_content(const renderer_t *renderer, const render_pass_t *pass);

#endif /* NN_RENDER_PLANAR_H */
