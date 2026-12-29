#ifndef NN_MESH_BATCH_H
#define NN_MESH_BATCH_H

#include "nn3d/scene.h"

/* Borrowed rigid geometry in batch-local coordinates. Share the same material object
 * across parts that may form one drawable. Use a new object to force a boundary. */
typedef struct {
    const mesh_cpu_t *mesh;
    const scene_material_t *material;
    texture_t texture;
    mat4_t local;
} mesh_part_t;

/* Bake the longest leading run with one material pointer and albedo texture ID.
 * Only combine parts that can share visibility, lighting, shadows and detail selection.
 * Keeps triangle order and shares exact vertex matches including all UV and tangent data.
 * Upload the result once with the first part's texture and material. Advance by *used
 * and repeat for other runs. Release each result with mesh_cpu_deinit.
 *
 * Pass zeroed output. Empty input, invalid geometry, singular or projective transforms,
 * missing textures and blended materials give MESH_ERR_ARG. Oversize gives MESH_ERR_LIMIT,
 * allocation failure MESH_ERR_ALLOC. On error both outputs remain unchanged. */
mesh_status_t mesh_batch_next(mesh_cpu_t *out, size_t *used, const mesh_part_t *parts,
                              size_t count);

#endif /* NN_MESH_BATCH_H */
