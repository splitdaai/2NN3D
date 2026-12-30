#ifndef NN_GLTF_H
#define NN_GLTF_H

#include "nn3d/animation.h"
#include "nn3d/scene.h"

enum { GLTF_NODE_NAME_BYTES = 64 }; /* Includes the terminating NUL. */

typedef enum {
    GLTF_OK = 0,
    GLTF_ERR_ARG,
    GLTF_ERR_FILE,
    GLTF_ERR_FORMAT,
    GLTF_ERR_UNSUPPORTED,
    GLTF_ERR_LIMIT,
    GLTF_ERR_ALLOC,
    GLTF_ERR_IMAGE,
    GLTF_ERR_CAPACITY,
    GLTF_ERR_SCENE,
    GLTF_ERR_UPLOAD,
    GLTF_ERR_MISSING
} gltf_status_t;

typedef struct gltf_asset gltf_asset_t;
typedef struct gltf_gpu gltf_gpu_t;

typedef struct {
    size_t nodes; /* Transform nodes in the selected scene. */
    size_t slots; /* Includes extra primitives on a multi-primitive node. */
    size_t meshes; /* One CPU mesh per triangle primitive. */
    size_t materials;
    size_t images;
    size_t clips; /* Joint transform clips. */
    size_t morph_targets;
    size_t morph_clips; /* Weight clips, indexed separately from joint clips. */
} gltf_info_t;

enum { GLTF_MORPH_TARGETS = 8 };

/* A weight per target in file order. Signed weights may extrapolate past one. */
typedef struct {
    size_t count;
    float weights[GLTF_MORPH_TARGETS];
} gltf_morph_pose_t;

typedef struct {
    size_t clip; /* NN_NONE selects the node's default pose. */
    double time_s;
    bool loop;
} gltf_morph_cursor_t;

typedef enum {
    GLTF_MAP_BASE_COLOR,
    GLTF_MAP_METALLIC_ROUGHNESS,
    GLTF_MAP_NORMAL,
    GLTF_MAP_EMISSIVE,
    GLTF_MAP_COUNT
} gltf_map_kind_t;

typedef struct {
    size_t image; /* Asset image index, or NN_NONE when absent. */
    texture_space_t space; /* sRGB for colour, linear for packed data or normals. */
} gltf_map_t;

typedef struct {
    mesh_cpu_t cpu; /* Each vertex holds its authored or generated tangent frame. */
    scene_material_t material;
    gltf_map_t maps[GLTF_MAP_COUNT];
    anim_weights_t *weights; /* One record per emitted vertex for a skinned mesh. */
    bool per_corner; /* Vertex i follows source index i in the triangle stream. */
} gltf_mesh_t;

typedef struct {
    uint8_t *pixels;
    int32_t width_px;
    int32_t height_px;
} gltf_image_t;

/* Optional caller-owned index for one placement. Keep the asset and scene alive
 * until the last lookup. Returned references only need the scene. */
typedef struct {
    const gltf_asset_t *asset;
    const scene_t *scene;
    nn_ref_t nodes[SCENE_MAX_NODES];
} gltf_instance_t;

typedef struct {
    size_t parent; /* Live slot or NN_NONE. */
    const gltf_gpu_t *gpu; /* NULL for a headless instance. */
    nn_ref_t *skin_nodes; /* Optional skinned primitive slots in mesh order. */
    size_t skin_capacity;
    gltf_instance_t *instance; /* Optional output, written only on successful placement. */
} gltf_placement_t;

/* Loads a glTF 2.0 scene from a trusted path. Relative buffer and image
 * paths can reach outside the document's directory.
 * Accepts static scenes or one skin with a single skinned mesh. Joint TRS channels
 * support STEP and LINEAR. Rotations accept float or normalized byte and short keys.
 * Morphs accept one unskinned primitive on one node with STEP or LINEAR weight clips.
 * Unsupported animation layouts fail with GLTF_ERR_UNSUPPORTED.
 * Both constructors set *out to NULL on failure. Release a success with gltf_asset_destroy. */
gltf_status_t gltf_asset_create(gltf_asset_t **out, const char *path);

/* Loads self-contained JSON or GLB without opening files. The input is borrowed
 * for this call and may start at any byte address. */
gltf_status_t gltf_asset_create_memory(gltf_asset_t **out, const uint8_t *bytes, size_t size);

/* Returns the imported counts, or zero counts for NULL. */
gltf_info_t gltf_asset_info(const gltf_asset_t *asset);

/* Borrows a primitive until asset destruction. NULL for a missing asset or invalid index. */
const gltf_mesh_t *gltf_asset_mesh(const gltf_asset_t *asset, size_t index);

/* Borrows top-row-first RGBA pixels until asset destruction. NULL for an invalid index. */
const gltf_image_t *gltf_asset_image(const gltf_asset_t *asset, size_t index);

/* Borrow the parent-first skeleton (including transform ancestors) for this asset.
 * Returns zero joints for NULL and static scenes. */
anim_skeleton_t gltf_asset_skeleton(const gltf_asset_t *asset);

/* Borrow one validated clip. Returns NULL for a missing asset or unknown index. */
const anim_clip_t *gltf_asset_clip(const gltf_asset_t *asset, size_t index);

/* Sample float weight keys. Clamp to the end poses or wrap at the last key.
 * Returns GLTF_ERR_ARG for a missing morph, invalid time, null output or unknown clip. */
gltf_status_t gltf_morph_sample(const gltf_asset_t *asset, gltf_morph_pose_t *out,
                                gltf_morph_cursor_t cursor);

/* Mix two finite poses with equal target counts. Either input can also be the output.
 * Returns GLTF_ERR_ARG for null pointers, invalid poses or a mix outside [0,1]. */
gltf_status_t gltf_morph_blend(gltf_morph_pose_t *out, const gltf_morph_pose_t *a,
                               const gltf_morph_pose_t *b, float mix);

/* Write primitive zero's posed vertices into separate caller storage using the original
 * indices. Capacity counts vertices. Discard scratch on any failure, including a
 * degenerate flat triangle, a nonfinite result or a tangent allocation failure. */
gltf_status_t gltf_morph_deform(const gltf_asset_t *asset, mesh_vertex_t *out, size_t capacity,
                                const gltf_morph_pose_t *pose);

/* Releases all CPU meshes, images, transforms and clips. Accepts NULL. */
void gltf_asset_destroy(gltf_asset_t *asset);

/* Adds the default scene (otherwise the first scene) in parent order. Local matrices
 * preserve glTF's +Z front. Give the parent a half turn about Y to face engine -Z.
 * Writes the number of new slots needed even on GLTF_ERR_CAPACITY. Failure leaves scene
 * unchanged. When placing a skin, supply skin_nodes with room for info.meshes
 * to receive generation-checked references for render_skin_t. Joint transforms
 * live in the skeleton and consume no scene slots.
 * Call scene_update after placement. Uploaded handles must outlive the nodes. */
gltf_status_t gltf_scene_add(scene_t *scene, size_t *out_needed, const gltf_asset_t *asset,
                             gltf_placement_t placement);

/* Match a nonempty, NUL-terminated name byte for byte. The first transform in
 * breadth-first placement order wins for duplicate names. Skin joints and names
 * with invalid UTF-8, embedded NULs or too many bytes are omitted, never truncated.
 * Return GLTF_ERR_LIMIT for an oversized query, GLTF_ERR_MISSING for no match,
 * or GLTF_ERR_SCENE if the matched node was removed. Set *out to NN_REF_NONE
 * on failure. Resolve a retained reference with scene_resolve_ref before use. */
gltf_status_t gltf_instance_find(const gltf_instance_t *instance, nn_ref_t *out, const char *name);

#endif /* NN_GLTF_H */
