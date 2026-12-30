#ifndef NN_CROWD_H
#define NN_CROWD_H

#include "nn3d/render.h"

typedef enum {
    CROWD_OK = 0,
    CROWD_ERR_ARG,
    CROWD_ERR_LIMIT,
    CROWD_ERR_ALLOC,
    CROWD_ERR_SHADER,
    CROWD_ERR_GL
} crowd_status_t;

/* An ordered loop of frame-major skin palettes, as written by anim_bake_loop.
 * matrix_count must be a nonzero multiple of mesh.joint_count. */
typedef struct {
    mesh_t mesh;
    texture_t albedo;
    const mat4_t *matrices;
    size_t matrix_count;
    float fog_per_m;
} crowd_desc_t;

typedef struct {
    instance_t root;
    float phase; /* Fractional frame offset in [0, frame_count). */
} crowd_actor_t;

/* With the context current, upload one immutable RGBA32F pose atlas.
 * Start with *out == NULL. Matrix storage can be released after this call.
 * The skinned mesh and opaque SRGB albedo must remain live until destruction.
 * Requires four texels per joint per frame. Returns CROWD_ERR_LIMIT when a
 * texture dimension exceeds the device limit. No actors are initially visible. */
crowd_status_t crowd_create(crowd_t **out, crowd_desc_t desc);

/* Replace all placements on the device. Only update when actors change.
 * An empty array hides the group. Invalid data leaves the old actors intact.
 * A GL error hides the group until the next successful upload. */
crowd_status_t crowd_set_actors(crowd_t *group, const crowd_actor_t *actors, size_t count);

/* Set a fractional playback frame. Finite positive and negative values wrap.
 * The vertex shader interpolates skin matrices and applies each actor's phase.
 * Sample more densely or use individual skeletons for large joint rotations. */
crowd_status_t crowd_seek(crowd_t *group, float frame);

/* Release owned GPU objects in their original context. NULL is safe. */
void crowd_destroy(crowd_t *group);

#endif /* NN_CROWD_H */
