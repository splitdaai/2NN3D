#ifndef NN_SCENE_H
#define NN_SCENE_H

#include <stdbool.h>
#include <stddef.h>

#include "nn3d/appearance.h"
#include "nn3d/id.h"
#include "nn3d/mat.h"
#include "nn3d/mesh.h"
#include "nn3d/mesh_cache.h"
#include "nn3d/quat.h"
#include "nn3d/texture.h"

/* Node capacity. Define NN3D_SCENE_MAX_NODES for the whole build to resize. */
#ifndef NN3D_SCENE_MAX_NODES
#define NN3D_SCENE_MAX_NODES 64
#endif

enum { SCENE_MAX_NODES = NN3D_SCENE_MAX_NODES };

typedef enum {
    SCENE_OK = 0,
    SCENE_ERR_ARG = -1,
    SCENE_ERR_FULL = -2,
    SCENE_ERR_PARENT = -3,
    SCENE_ERR_BOUNDS = -4,
    SCENE_ERR_CHILDREN = -5,
    SCENE_ERR_STALE = -6,
    SCENE_ERR_GENERATIONS = -7
} scene_status_t;

typedef enum {
    SCENE_POSE_TRS = 0,
    SCENE_POSE_MANUAL = 1
} scene_pose_t;

/* Previous fixed-step local transform. Valid only until a parent or pose mode changes. */
typedef struct {
    vec3_t position;
    vec3_t scale;
    quat_t rotation;
    bool valid;
} scene_history_t;

typedef enum {
    SCENE_OPAQUE = 0,
    SCENE_CUTOUT,
    SCENE_BLENDED
} scene_blend_t;

/* Procedural relief on horizontal surfaces, anchored to absolute XZ metres.
 * Strength in [0, 1] adjusts albedo and slope together. Zero skips the effect.
 * Cell size ranges from 0.001 to 1024 metres. Zero is allowed only when disabled. */
typedef struct {
    float cell_m;
    float strength;
} scene_grain_t;

/* Albedo is the sRGB texture decoded to linear RGB times tint. Zero fog density disables fog.
 * New nodes start with scene_material_default(). Tint-only initializers keep Lambert shading.
 * Enable ggx to use the additional factors and borrowed maps. Use TEXTURE_LINEAR on normal
 * and metallic-roughness maps, TEXTURE_SRGB on emissive colour. An empty handle means no map.
 *
 * Opaque ignores texture alpha. Cutouts discard alpha below cutoff in both passes.
 * Blended surfaces multiply straight texture alpha by opacity, receive shadows but never
 * cast them. The shader premultiplies the final colour for ONE, ONE_MINUS_SRC_ALPHA.
 * Set opacity explicitly for a blended surface. */
typedef struct {
    vec3_t tint;
    float fog_per_m;
    scene_blend_t blend;
    float cutoff;
    float opacity;
    bool no_shadow;
    bool ggx;
    float metallic; /* [0, 1], multiplied by the packed blue channel. */
    float roughness; /* [0, 1] perceptual, multiplied by the packed green channel. */
    texture_t metallic_roughness; /* Numeric RGB. Green is roughness and blue is metallic. */
    float occlusion_strength; /* [0, 1], using red in the same map. Zero ignores red. */
    texture_t normal_map; /* Tangent space, +Y up. Flat RGB8 is (128, 128, 255). */
    float normal_scale; /* Multiply tangent-space X and Y. Default 1, zero flattens. */
    vec3_t emissive; /* Linear colour, independent of light and shadow. */
    float emissive_strength;
    texture_t emissive_map; /* Decoded RGB multiplies the emissive colour. */
    bool water; /* Apply the view's water tint and ripples on this material only. */
    bool override_surface; /* Use the response below in place of the view default. */
    surface_response_t surface;
    float clearcoat; /* [0, 1] strength of a second dielectric GGX lobe. */
    float clearcoat_roughness; /* [0, 1] perceptual roughness of the coat alone. */
    float transmission; /* [0, 1] fraction of dielectric diffuse light replaced by refraction. */
    scene_grain_t grain;
} scene_material_t;

enum { SCENE_MAX_LODS = 4, SCENE_MAX_REPEATS = 4096 };

/* One anchored row of opaque or cutout scenery. Zero count disables it. Otherwise
 * count includes the fixed original. Each copy i = 1..count-1 adds local offset
 * i*step_m + excursion_m*sin(time_s*speed_rad_s + i*stride_rad). Use the view's
 * simulation time for every pass. The row shares visibility and mesh selection. */
typedef struct {
    vec3_t step_m;
    vec3_t excursion_m;
    float speed_rad_s;
    float stride_rad;
    uint32_t count; /* Zero or 2 through SCENE_MAX_REPEATS. */
} scene_repeat_t;

/* Without a cache the ordinary mesh is level zero. Each following mesh has a strictly
 * smaller positive switch radius in drawable pixels. Use one common local origin. */
typedef struct {
    mesh_t mesh;
    float below_px;
    size_t slot; /* With a cache, the optional finer side of this transition. */
    float error_m; /* Local deviation from finest on the coarser side. */
} scene_lod_t;

/* Zero disables each cull. Distance is measured to the node origin. The radius threshold
 * uses the largest sphere across all levels. count is the number of additional meshes.
 * finest is the highest quality allowed, from 0 (base) through count (coarsest).
 * The same descriptor serves any target. Keep all supplied meshes live while borrowed. */
typedef struct {
    float max_distance_m;
    float min_radius_px;
    size_t count;
    scene_lod_t levels[SCENE_MAX_LODS - 1];
    size_t finest;
    /* Optional screen-error mode for rigid models. The ordinary drawable is now the
     * permanent coarsest level (count). For each i < count, levels[i].slot supplies
     * mesh i and levels[i].error_m describes level i+1. Errors strictly increase.
     * Set a positive pixel tolerance and a common local radius covering absent meshes. */
    const mesh_cache_t *cache;
    float max_error_px;
    float radius_m;
    /* Optional upright foliage. Each metre above the authored local root plane responds
     * linearly to wind. Zero response leaves the entire drawable rigid. */
    float wind_root_m;
    float wind_response;
    scene_repeat_t repeat;
} scene_detail_t;

/* parent is NN_NONE for a root. A non-root parent index is less than this
 * node's index, so one forward pass builds world matrices. pose selects
 * whether local is rebuilt from TRS or kept as last written. */
typedef struct {
    size_t parent;
    scene_pose_t pose;
    vec3_t position;
    quat_t rotation;
    vec3_t scale;
    scene_history_t previous;
    mat4_t local;
    mat4_t world;
    mesh_t mesh;
    texture_t texture;
    scene_material_t material;
    const scene_detail_t *detail;

    uint64_t generation; /* Unique for the lifetime of this allocation. */
    bool occupied;
    bool visible;
} scene_node_t;

/* Absolute metres. Subtract the origin in double precision before narrowing to floats. */
typedef struct {
    double x;
    double y;
    double z;
} scene_point_t;

/* Private traversal data. Live slots form a dense parent-first sequence. The other
 * arrays use stable slot indices so checking an unchanged branch touches no mesh data. */
typedef struct {
    uint32_t slots[SCENE_MAX_NODES];
    uint32_t parent[SCENE_MAX_NODES];
    bool changed[SCENE_MAX_NODES];
    size_t count;
    bool pending;
    bool reorder;
} scene_transforms_t;

/* Only slots below count participate in the graph. For a vacant slot in this range,
 * only occupied is defined. scene_add initializes every field before a slot becomes live. */
typedef struct {
    scene_node_t nodes[SCENE_MAX_NODES];
    size_t count; /* Slot iteration limit, including holes. */
    scene_point_t origin; /* Absolute position of local (0, 0, 0). Set via scene_rebase. */
    scene_transforms_t transforms;
} scene_t;

/* Clears the graph. */
scene_status_t scene_init(scene_t *scene);

/* Allocates a slot above parent, reusing holes when possible. Parent must be a live node
 * or NN_NONE. Fails with SCENE_ERR_ARG on a NULL argument, SCENE_ERR_FULL when
 * no slot above parent is free (even if lower slots are vacant), or SCENE_ERR_PARENT
 * when parent is not a legal root link. Exhausted generations return SCENE_ERR_GENERATIONS. */
scene_status_t scene_add(scene_t *scene, size_t *out_node, size_t parent);

/* Captures a live node for later use. Both pointers are required. */
scene_status_t scene_capture_ref(const scene_t *scene, nn_ref_t *out, size_t node);

/* Resolves a captured reference for immediate use. Both pointers are required.
 * A removed or replaced node returns SCENE_ERR_STALE. An invalid slot or zero generation returns
 * SCENE_ERR_BOUNDS. Failure leaves the output unchanged. */
scene_status_t scene_resolve_ref(const scene_t *scene, size_t *out, nn_ref_t ref);

/* Removes a leaf, preserving other indices and borrowed GPU handles. Remove bodies
 * referring to the leaf first. The removed index is invalid until reassigned.
 * Retain a scene_capture_ref reference across removal or graph reinitialization.
 * Returns SCENE_ERR_CHILDREN for a node with children or SCENE_ERR_BOUNDS for a vacant slot. */
scene_status_t scene_remove(scene_t *scene, size_t node);

/* Writes the local translation. Fails with SCENE_ERR_ARG on NULL.
 * Fails with SCENE_ERR_BOUNDS when node is outside the graph. */
scene_status_t scene_set_position(scene_t *scene, size_t node, vec3_t position);

/* Writes pitch, yaw, roll in radians. Failure modes match scene_set_position. */
scene_status_t scene_set_euler(scene_t *scene, size_t node, vec3_t euler_rad);

/* Sets a frame-driven rotation at both interpolation endpoints. Translation and scale keep
 * their fixed-step history. Failure modes match scene_set_euler. */
scene_status_t scene_set_euler_immediate(scene_t *scene, size_t node, vec3_t euler_rad);

/* Sets the local rotation. Rejects a zero or non-finite magnitude with SCENE_ERR_ARG. */
scene_status_t scene_set_rotation(scene_t *scene, size_t node, quat_t rotation);

/* Applies frame-driven position immediately, preserving other fixed-step history. */
scene_status_t scene_set_position_immediate(scene_t *scene, size_t node, vec3_t value);

/* Applies frame-driven rotation immediately, preserving other fixed-step history. */
scene_status_t scene_set_rotation_immediate(scene_t *scene, size_t node, quat_t value);

/* Writes the local scale. Failure modes match scene_set_position. */
scene_status_t scene_set_scale(scene_t *scene, size_t node, vec3_t scale);

/* Selects TRS rebuild or a caller-written local matrix. */
scene_status_t scene_set_pose(scene_t *scene, size_t node, scene_pose_t pose);

/* Stores a local matrix. Sets the pose to manual. */
scene_status_t scene_set_local(scene_t *scene, size_t node, mat4_t local);

/* Reparents a node. The new parent must be NN_NONE or an index below node. */
scene_status_t scene_set_parent(scene_t *scene, size_t node, size_t parent);

/* Stores a non-owning drawable. Marks the node visible. */
scene_status_t scene_set_drawable(scene_t *scene, size_t node, mesh_t mesh, texture_t texture);

/* True for a valid material, including any enabled surface override. False for NULL. */
bool scene_is_material_valid(const scene_material_t *material);

/* Opaque white, fully rough GGX dielectric with no data maps, emission or fog. */
scene_material_t scene_material_default(void);

/* Returns SCENE_ERR_ARG for unknown blend modes, opacity, cutoff, metallic or roughness
 * outside [0, 1], negative or nonfinite colour, fog or emission, nonfinite normal scale,
 * emission exceeding float range, invalid grain settings, an invalid enabled surface override
 * or nonempty map handles without positive dimensions. */
scene_status_t scene_set_material(scene_t *scene, size_t node, scene_material_t material);

/* Borrows an immutable table, including across presentation copies. Pass NULL to clear it.
 * With a cache, call scene_set_drawable first. The permanent coarse mesh must be live,
 * indexed and no larger than radius_m. Cache slots may be empty. A missing or invalid
 * coarse mesh, invalid distances, levels or row parameters return SCENE_ERR_ARG.
 * Active repeats require finite vectors and angles. Blended rows fail queue building. */
scene_status_t scene_set_detail(scene_t *scene, size_t node, const scene_detail_t *detail);

/* Shows or hides a node. A hidden node is not drawn. */
scene_status_t scene_set_visible(scene_t *scene, size_t node, bool visible);

/* Rebuilds all transforms, including after direct edits to public node fields. */
void scene_update(scene_t *scene);

/* Update setter-driven changes and descendants, returning the number of world matrices
 * rebuilt. Use scene_update after raw node writes before using either changed path. */
size_t scene_update_changed(scene_t *scene);

/* Convert between absolute and origin-relative coordinates. A nonfinite input or an
 * out-of-range result returns SCENE_ERR_ARG without writing the destination. */
scene_status_t scene_to_local(const scene_t *scene, vec3_t *out, scene_point_t absolute);
scene_status_t scene_to_absolute(const scene_t *scene, scene_point_t *out, vec3_t local);

/* Shift all roots (including valid interpolation history) into a new coordinate frame.
 * Preserves child transforms, generations and borrowed resources. Rebuilds world matrices.
 * Non-affine manual roots and invalid translations return SCENE_ERR_ARG atomically.
 * External world-space data, including terrain, must use the same coordinate frame. */
scene_status_t scene_rebase(scene_t *scene, scene_point_t origin);

/* Convert an absolute point to local coordinates. Beyond one cell from the origin
 * along X or Z, first rebase both horizontal axes to the nearest grid point. Keep
 * the vertical origin. A nonpositive or nonfinite cell size, invalid coordinates
 * or a failed rebase returns SCENE_ERR_ARG without changing the scene or output. */
scene_status_t scene_center_xz(scene_t *scene, vec3_t *out, scene_point_t absolute,
                               double cell_m);

/* Saves live local transforms immediately before a fixed step. */
scene_status_t scene_snapshot(scene_t *scene);

/* Builds a separate presentation graph in fresh or reused storage. Preserves slots and
 * references, leaving storage beyond count untouched. TRS nodes interpolate in parent
 * space. Manual matrices use their current local transform. Fails on aliasing or alpha
 * outside [0,1]. */
scene_status_t scene_interpolate(const scene_t *scene, scene_t *out, float alpha);

/* Same contract as scene_interpolate, reusing source transforms where interpolation
 * and setters left them unchanged. Call scene_update after direct node edits first. */
scene_status_t scene_interpolate_changed(const scene_t *scene, scene_t *out, float alpha);

/* Append a root to the display graph after scene_interpolate, leaving simulation slots
 * untouched. Its world transform is ready for drawing. Supply a separate zero-initialized
 * reference per decoration and pass it back each frame to retain draw history at the
 * same slot. A moved slot gets a new generation. Returns SCENE_ERR_FULL at capacity,
 * SCENE_ERR_ARG for NULL or a duplicate, and leaves both arguments intact on failure. */
scene_status_t scene_present_root(scene_t *view, nn_ref_t *root, vec3_t position);

/* Copies the local translation. */
scene_status_t scene_position(const scene_t *scene, vec3_t *out_position, size_t node);

/* Reconstructs local Euler angles from the quaternion. Yaw wraps to [-pi, pi].
 * At a pitch pole roll is zero and yaw carries the remaining rotation. */
scene_status_t scene_euler(const scene_t *scene, vec3_t *out_euler, size_t node);

/* Copies the world translation. */
scene_status_t scene_world_position(const scene_t *scene, vec3_t *out_position, size_t node);

/* World forward flattened onto the XZ plane. Zero when the node looks straight up. */
scene_status_t scene_planar_forward(const scene_t *scene, vec3_t *out_forward, size_t node);

/* Copies the world matrix. */
scene_status_t scene_world(const scene_t *scene, mat4_t *out_world, size_t node);

#endif /* NN_SCENE_H */
