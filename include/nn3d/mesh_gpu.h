#ifndef NN_MESH_GPU_H
#define NN_MESH_GPU_H

#include "nn3d/animation.h"
#include "nn3d/mesh.h"

/* Uploads vertices to a new GPU mesh. The CPU copy stays with the caller.
 * Fails with MESH_ERR_ARG on a NULL or empty mesh, MESH_ERR_LIMIT when the
 * index count does not fit the handle, MESH_ERR_GL when the device refuses
 * the buffers. */
mesh_status_t mesh_upload(mesh_t *out_mesh, const mesh_cpu_t *cpu);

/* Upload a rigid triangle list with meshlet culling in scene colour passes. Keeps the
 * original index order. The bounds share the GPU buffers' lifetime. Release the owning
 * handle once via mesh_deinit. Borrowed copies expire with it. Also rejects malformed
 * triangles or invalid positions, and may return MESH_ERR_ALLOC for the bounds.
 * Set max_draws to 1 through MESHLET_MAX_DRAWS per node per view. A cap of 1
 * trims the hidden prefix and suffix without introducing additional draws. */
mesh_status_t mesh_upload_meshlets(mesh_t *out_mesh, const mesh_cpu_t *cpu,
                                   size_t max_draws);

/* As mesh_upload, with one four-joint influence record per vertex. Copies and
 * normalizes weights. Invalid records return MESH_ERR_ARG. Allocation may fail. */
mesh_status_t mesh_upload_skin(mesh_t *out_mesh, const mesh_cpu_t *cpu,
                               const anim_weights_t *weights, size_t joint_count);

/* Draws an uploaded triangle mesh. The mesh must be live. */
void mesh_draw(mesh_t mesh);

/* Deletes GPU buffers and optional meshlet bounds. Safe on an empty handle. */
void mesh_deinit(mesh_t *mesh);

#endif /* NN_MESH_GPU_H */
