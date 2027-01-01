#ifndef NN_GLTF_GPU_INTERNAL_H
#define NN_GLTF_GPU_INTERNAL_H

#include "nn3d/gltf.h"

/* glTF can use one image for both colour and data. Upload once per required encoding. */
typedef struct {
    texture_t by_space[TEXTURE_SPACE_COUNT];
} gltf_maps_t;

/* An upload owns its handles. Scene placement borrows them by asset index. */
struct gltf_gpu {
    const gltf_asset_t *asset;
    mesh_t *meshes;
    gltf_maps_t *images;
    texture_t white;
    mesh_vertex_t *posed; /* Allocated on the first dynamic morph. */
};

#endif /* NN_GLTF_GPU_INTERNAL_H */
