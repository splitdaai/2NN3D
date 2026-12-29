#ifndef NN_DRAW_OCCLUSION_H
#define NN_DRAW_OCCLUSION_H

#include "nn3d/draw_queue.h"

/* Mask only colour submissions in the already gathered view. Never remove casters. */
void draw_occlude(draw_queue_t *queue, const scene_t *scene, const draw_view_t *view, mat4_t clip);

#endif
