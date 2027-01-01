#ifndef NN_GLTF_GPU_H
#define NN_GLTF_GPU_H

#include "nn3d/gltf.h"

/* Uploads the asset once in a current graphics context. The asset must outlive the upload.
 * On failure *out is NULL. */
gltf_status_t gltf_gpu_create(gltf_gpu_t **out, const gltf_asset_t *asset);

/* Stream a posed primitive into this upload's vertex buffer. Returns a borrowed mesh
 * with its updated radius on success. Rebind every scene copy using scene_set_drawable
 * before drawing. Invalidate cached shadows and advance planar_surface_t.revision for
 * each affected mirror on every pose change, even with shadow caching disabled.
 * Use one upload per concurrent pose.
 * Requires a morphable asset, a current context and a valid pose. */
gltf_status_t gltf_gpu_morph(gltf_gpu_t *gpu, mesh_t *out, const gltf_morph_pose_t *pose);

/* Releases GPU resources with their context current. Accepts NULL. */
void gltf_gpu_destroy(gltf_gpu_t *gpu);

#endif /* NN_GLTF_GPU_H */
