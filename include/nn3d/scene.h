#ifndef NN_SCENE_H
#define NN_SCENE_H

#include <stdbool.h>
#include <stddef.h>

#include "nn3d/id.h"
#include "nn3d/mat.h"
#include "nn3d/mesh.h"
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

/* Linear RGB tint and exponential fog density per metre. Zero density disables fog. */
typedef struct {
    vec3_t tint;
    float fog_per_m;
} scene_material_t;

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

    uint64_t generation; /* Unique for the lifetime of this allocation. */
    bool occupied;
    bool visible;
} scene_node_t;

/* Only slots below count participate in the graph. For a vacant slot in this range,
 * only occupied is defined. scene_add initializes every field before a slot becomes live. */
typedef struct {
    scene_node_t nodes[SCENE_MAX_NODES];
    size_t count; /* Slot iteration limit, including holes. */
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

/* Stores a material. Fails with SCENE_ERR_ARG for a negative or nonfinite fog density. */
scene_status_t scene_set_material(scene_t *scene, size_t node, scene_material_t material);

/* Shows or hides a node. A hidden node is not drawn. */
scene_status_t scene_set_visible(scene_t *scene, size_t node, bool visible);

/* Rebuilds every world matrix. Parent links stay below their children. */
void scene_update(scene_t *scene);

/* Saves live local transforms immediately before a fixed step. */
scene_status_t scene_snapshot(scene_t *scene);

/* Builds a separate presentation graph in fresh or reused storage. Preserves slots and
 * references, leaving storage beyond count untouched. TRS nodes interpolate in parent
 * space. Manual matrices use their current local transform. Fails on aliasing or alpha
 * outside [0,1]. */
scene_status_t scene_interpolate(const scene_t *scene, scene_t *out, float alpha);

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
