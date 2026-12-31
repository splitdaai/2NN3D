#ifndef NN_SCENE_INTERNAL_H
#define NN_SCENE_INTERNAL_H

#include "nn3d/scene.h"

/* True when the borrowed table fits storage with a reachable finest level. NULL is false. */
bool scene_has_valid_lod_range(const scene_detail_t *detail);

/* Maximum extra local radius of the anchored row, or negative for invalid input. */
float scene_repeat_extent(const scene_repeat_t *repeat);

#endif /* NN_SCENE_INTERNAL_H */
