#ifndef NN_PHYSICS_RAY_H
#define NN_PHYSICS_RAY_H

#include "nn3d/physics.h"

/* Cast against the world's shapes at the given simulation or interpolated poses.
 * Each body reference must still resolve in poses. Neither graph is changed. */
physics_status_t physics_cast_segment_at(float *out_fraction, const physics_world_t *world,
                                         const scene_t *poses, physics_ray_t ray);

#endif /* NN_PHYSICS_RAY_H */
