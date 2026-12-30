#ifndef NN_GLTF_IMPORT_H
#define NN_GLTF_IMPORT_H

#include "cgltf.h"
#include "gltf_internal.h"

#define GLTF_CLEARCOAT "KHR_materials_clearcoat"
#define GLTF_TRANSMISSION "KHR_materials_transmission"

/* Protects both 32-bit and 64-bit builds from unbounded expansion at load time. */
enum {
    GLTF_MAX_BYTES = 64 * 1024 * 1024,
    GLTF_MAX_ITEMS = 16384,
    GLTF_Z = 2,
    GLTF_W = 3,
    GLTF_XYZ = GLTF_Z + 1,
    GLTF_XYZW = GLTF_W + 1
};

/* A borrowed path or a borrowed byte span. Only a path permits external files. */
typedef struct {
    const char *path;
    const uint8_t *bytes;
    size_t size;
} gltf_source_t;

/* One entry per source node. Joint is NN_NONE for objects outside the skeleton. */
typedef struct {
    size_t joint;
    bool weighted;
} gltf_target_t;

/* Only for functions that acquire no resources. */
#define GLTF_TRY(expr)                             \
    do {                                           \
        gltf_status_t gltf_try_status_ = (expr);   \
        if (gltf_try_status_ != GLTF_OK)           \
            return gltf_try_status_;               \
    } while (0)

/* Deducts count elements from the byte budget only if the entire span fits. */
gltf_status_t gltf_charge_bytes(size_t *remaining, size_t count, size_t stride);

/* Read one skin. All clips share a byte budget for decoded times and values. */
gltf_status_t gltf_read_skin(gltf_asset_t *asset, const cgltf_data *data, size_t clip_bytes);

/* Decode animation channels into the remapped skeleton before releasing the document. */
gltf_status_t gltf_read_clips(gltf_asset_t *asset, const cgltf_data *data,
                              const gltf_target_t *targets, size_t remaining);

/* Checks layout before cgltf or the mesh reader touches any binary accessor. */
gltf_status_t gltf_validate(cgltf_data *data);

/* Converts all primitives within one byte budget. The asset owns partial results. */
gltf_status_t gltf_read_meshes(gltf_asset_t *asset, const cgltf_data *data, size_t remaining);

/* Copy optional weight tracks and target arrays within the remaining mesh budget. */
gltf_status_t gltf_read_morph(gltf_asset_t *asset, const cgltf_data *data, size_t remaining);

/* Release complete or partial morph data. Safe for an asset with no morphs. */
void gltf_free_morph(gltf_asset_t *asset);

/* Synthesizes missing normals and UV tangents from the indexed triangles. */
gltf_status_t gltf_complete_frame(gltf_mesh_t *mesh, bool normals, bool tangents);

/* Decodes top-first RGBA images within one byte budget. NULL path forbids file access. */
gltf_status_t gltf_read_images(gltf_asset_t *asset, const cgltf_data *data,
                               const char *path, size_t remaining);

/* Saves local transforms in parent order for repeatable scene placement. */
gltf_status_t gltf_read_nodes(gltf_asset_t *asset, const cgltf_data *data);

#endif /* NN_GLTF_IMPORT_H */
