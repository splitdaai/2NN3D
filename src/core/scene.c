/* scene.c: owns the bounded node graph and parent-before-child world matrices. */

#include <assert.h>
#include <math.h>
#include <stddef.h>

#include "generation.h"
#include "nn3d/id.h"
#include "nn3d/scene.h"

enum { SCENE_BASIS_AXES = MAT_ORDER - 1 };

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define SCENE_TRY(expr)                       \
    do {                                      \
        scene_status_t scene_try_s_ = (expr); \
        if (scene_try_s_ != SCENE_OK)         \
            return scene_try_s_;              \
    } while (0)

/* Presents one slot after its parent, marking a vacant slot without copying stale fields. */
static void scene_present_slot(scene_t *view, size_t idx, const scene_node_t *source, float alpha);

/* Interpolates one borrowed TRS node in place in the presentation graph. */
static void scene_blend_node(scene_node_t *node, float alpha);

/* Finds the first unused slot at or above first, including the append position. */
static size_t scene_find_free_slot(const scene_t *scene, size_t first);

/* Excludes trailing vacancies from the iteration range. */
static void scene_trim_slots(scene_t *scene);

/* True when parent may be linked under node. */
static bool scene_parent_ok(const scene_t *scene, size_t node, size_t parent);

/* Rejects a NULL scene or an out-of-range node. */
static scene_status_t scene_validate(const scene_t *scene, size_t node);

/* Rejects a NULL output pointer. Fails with SCENE_ERR_ARG. */
static scene_status_t scene_validate_out(const void *out);

/* Zeroes a new node and records its parent. */
static void scene_clear_node(scene_node_t *node, size_t parent);

/* Rebuilds one node's local matrix, then its world matrix. */
static void scene_compose(scene_t *scene, size_t idx);

/* Builds a TRS node's local matrix by scaling the rotated basis columns. */
static mat4_t scene_local_trs(const scene_node_t *node);

/* Writes the local translation. */
static void scene_write_position(scene_t *scene, size_t node, vec3_t position);

/* Writes the local euler. */
static void scene_write_euler(scene_t *scene, size_t node, vec3_t euler_rad);

/* Writes the local scale. */
static void scene_write_scale(scene_t *scene, size_t node, vec3_t scale);

scene_status_t scene_init(scene_t *scene)
{
    if (scene == NULL)
        return SCENE_ERR_ARG;
    scene->count = 0;
    return SCENE_OK;
}

scene_status_t scene_add(scene_t *scene, size_t *out_node, size_t parent)
{
    if (scene == NULL)
        return SCENE_ERR_ARG;
    if (out_node == NULL)
        return SCENE_ERR_ARG;
    if (!scene_parent_ok(scene, scene->count, parent))
        return SCENE_ERR_PARENT;

    size_t first = nn_is_none(parent) ? 0 : parent + 1;
    size_t slot = scene_find_free_slot(scene, first);
    if (slot == SCENE_MAX_NODES)
        return SCENE_ERR_FULL;
    uint64_t generation = nn_issue_generation();
    if (generation == 0)
        return SCENE_ERR_GENERATIONS;
    scene_clear_node(&scene->nodes[slot], parent);
    scene->nodes[slot].generation = generation;
    *out_node = slot;
    if (slot == scene->count)
        scene->count++;
    return SCENE_OK;
}

scene_status_t scene_capture_ref(const scene_t *scene, nn_ref_t *out, size_t node)
{
    if (out == NULL)
        return SCENE_ERR_ARG;
    SCENE_TRY(scene_validate(scene, node));
    *out = (nn_ref_t){ .slot = node, .generation = scene->nodes[node].generation };
    return SCENE_OK;
}

scene_status_t scene_resolve_ref(const scene_t *scene, size_t *out, nn_ref_t ref)
{
    if (out == NULL)
        return SCENE_ERR_ARG;
    if (scene == NULL)
        return SCENE_ERR_ARG;
    if (ref.slot >= SCENE_MAX_NODES || ref.generation == 0)
        return SCENE_ERR_BOUNDS;
    if (ref.slot >= scene->count || !scene->nodes[ref.slot].occupied ||
        scene->nodes[ref.slot].generation != ref.generation)
        return SCENE_ERR_STALE;
    *out = ref.slot;
    return SCENE_OK;
}

scene_status_t scene_remove(scene_t *scene, size_t node)
{
    SCENE_TRY(scene_validate(scene, node));
    for (size_t child = node + 1; child < scene->count; child++) {
        if (scene->nodes[child].occupied && scene->nodes[child].parent == node)
            return SCENE_ERR_CHILDREN;
    }
    scene->nodes[node].occupied = false;
    scene_trim_slots(scene);
    return SCENE_OK;
}

scene_status_t scene_set_position(scene_t *scene, size_t node, vec3_t position)
{
    SCENE_TRY(scene_validate(scene, node));
    scene_write_position(scene, node, position);
    return SCENE_OK;
}

scene_status_t scene_set_euler(scene_t *scene, size_t node, vec3_t euler_rad)
{
    SCENE_TRY(scene_validate(scene, node));
    scene_write_euler(scene, node, euler_rad);
    return SCENE_OK;
}

scene_status_t scene_set_euler_immediate(scene_t *scene, size_t node, vec3_t euler_rad)
{
    SCENE_TRY(scene_set_euler(scene, node, euler_rad));
    scene_node_t *target = &scene->nodes[node];
    target->previous.rotation = target->rotation;
    return SCENE_OK;
}

scene_status_t scene_set_rotation(scene_t *scene, size_t node, quat_t rotation)
{
    SCENE_TRY(scene_validate(scene, node));
    quat_status_t status = quat_normalize(&rotation, rotation);
    if (status != QUAT_OK)
        return SCENE_ERR_ARG;
    scene->nodes[node].rotation = rotation;
    return SCENE_OK;
}

scene_status_t scene_set_position_immediate(scene_t *scene, size_t node, vec3_t value)
{
    SCENE_TRY(scene_set_position(scene, node, value));
    scene_node_t *target = &scene->nodes[node];
    target->previous.position = target->position;
    return SCENE_OK;
}

scene_status_t scene_set_rotation_immediate(scene_t *scene, size_t node, quat_t value)
{
    SCENE_TRY(scene_set_rotation(scene, node, value));
    scene_node_t *target = &scene->nodes[node];
    target->previous.rotation = target->rotation;
    return SCENE_OK;
}

scene_status_t scene_set_scale(scene_t *scene, size_t node, vec3_t scale)
{
    SCENE_TRY(scene_validate(scene, node));
    scene_write_scale(scene, node, scale);
    return SCENE_OK;
}

scene_status_t scene_set_pose(scene_t *scene, size_t node, scene_pose_t pose)
{
    SCENE_TRY(scene_validate(scene, node));
    assert(pose == SCENE_POSE_TRS || pose == SCENE_POSE_MANUAL);
    if (scene->nodes[node].pose != pose)
        scene->nodes[node].previous.valid = false;
    scene->nodes[node].pose = pose;
    return SCENE_OK;
}

scene_status_t scene_set_local(scene_t *scene, size_t node, mat4_t local)
{
    SCENE_TRY(scene_validate(scene, node));
    scene->nodes[node].local = local;
    scene->nodes[node].previous.valid = false;
    scene->nodes[node].pose = SCENE_POSE_MANUAL;
    return SCENE_OK;
}

scene_status_t scene_set_parent(scene_t *scene, size_t node, size_t parent)
{
    SCENE_TRY(scene_validate(scene, node));
    if (!scene_parent_ok(scene, node, parent))
        return SCENE_ERR_PARENT;
    if (scene->nodes[node].parent != parent)
        scene->nodes[node].previous.valid = false;
    scene->nodes[node].parent = parent;
    return SCENE_OK;
}

scene_status_t scene_set_drawable(scene_t *scene, size_t node, mesh_t mesh, texture_t texture)
{
    SCENE_TRY(scene_validate(scene, node));
    scene->nodes[node].mesh = mesh;
    scene->nodes[node].texture = texture;
    return scene_set_visible(scene, node, true);
}

scene_status_t scene_set_material(scene_t *scene, size_t node, scene_material_t material)
{
    SCENE_TRY(scene_validate(scene, node));
    if (!isfinite(material.fog_per_m) || material.fog_per_m < 0)
        return SCENE_ERR_ARG;
    scene->nodes[node].material = material;
    return SCENE_OK;
}

scene_status_t scene_set_visible(scene_t *scene, size_t node, bool visible)
{
    SCENE_TRY(scene_validate(scene, node));
    scene_node_t *target = &scene->nodes[node];
    if (visible && !target->visible)
        target->previous.valid = false;
    target->visible = visible;
    return SCENE_OK;
}

void scene_update(scene_t *scene)
{
    assert(scene != NULL);
    assert(scene->count <= (size_t)SCENE_MAX_NODES);
    for (size_t idx = 0; idx < scene->count; idx++) {
        if (scene->nodes[idx].occupied)
            scene_compose(scene, idx);
    }
}

scene_status_t scene_snapshot(scene_t *scene)
{
    if (scene == NULL)
        return SCENE_ERR_ARG;
    for (size_t idx = 0; idx < scene->count; idx++) {
        scene_node_t *node = &scene->nodes[idx];
        if (node->occupied)
            node->previous = (scene_history_t){ .position = node->position, .scale = node->scale,
                .rotation = node->rotation, .valid = node->pose == SCENE_POSE_TRS };
    }
    return SCENE_OK;
}

scene_status_t scene_interpolate(const scene_t *scene, scene_t *out, float alpha)
{
    if (scene == NULL || out == NULL || scene == out || !(alpha >= 0 && alpha <= 1))
        return SCENE_ERR_ARG;
    /* A parent always precedes its children, so each world matrix is ready on first use. */
    out->count = scene->count;
    for (size_t idx = 0; idx < out->count; idx++)
        scene_present_slot(out, idx, &scene->nodes[idx], alpha);
    return SCENE_OK;
}

scene_status_t scene_position(const scene_t *scene, vec3_t *out_position, size_t node)
{
    SCENE_TRY(scene_validate(scene, node));
    SCENE_TRY(scene_validate_out(out_position));
    *out_position = scene->nodes[node].position;
    return SCENE_OK;
}

scene_status_t scene_euler(const scene_t *scene, vec3_t *out_euler, size_t node)
{
    SCENE_TRY(scene_validate(scene, node));
    SCENE_TRY(scene_validate_out(out_euler));
    *out_euler = quat_euler(scene->nodes[node].rotation);
    return SCENE_OK;
}

scene_status_t scene_world_position(const scene_t *scene, vec3_t *out_position, size_t node)
{
    SCENE_TRY(scene_validate(scene, node));
    SCENE_TRY(scene_validate_out(out_position));
    *out_position = mat_translation(scene->nodes[node].world);
    return SCENE_OK;
}

scene_status_t scene_planar_forward(const scene_t *scene, vec3_t *out_forward, size_t node)
{
    SCENE_TRY(scene_validate(scene, node));
    SCENE_TRY(scene_validate_out(out_forward));
    vec3_t forward = mat_forward(scene->nodes[node].world);
    forward.y = 0.0f;
    *out_forward = vec_normalize(forward);
    return SCENE_OK;
}

scene_status_t scene_world(const scene_t *scene, mat4_t *out_world, size_t node)
{
    SCENE_TRY(scene_validate(scene, node));
    SCENE_TRY(scene_validate_out(out_world));
    *out_world = scene->nodes[node].world;
    return SCENE_OK;
}

static bool scene_parent_ok(const scene_t *scene, size_t node, size_t parent)
{
    assert(scene != NULL);
    if (nn_is_none(parent))
        return true;
    if (parent >= scene->count || !scene->nodes[parent].occupied)
        return false;
    if (parent >= node)
        return false;
    return true;
}

static size_t scene_find_free_slot(const scene_t *scene, size_t first)
{
    assert(scene != NULL && first <= scene->count);
    size_t slot = first;
    while (slot < scene->count && scene->nodes[slot].occupied)
        slot++;
    return slot;
}

static void scene_clear_node(scene_node_t *node, size_t parent)
{
    assert(node != NULL);
    node->previous = (scene_history_t){0};
    node->occupied = true;
    node->parent = parent;
    node->pose = SCENE_POSE_TRS;
    node->position = vec_zero();
    node->rotation = quat_identity();
    node->scale = vec_make(1.0f, 1.0f, 1.0f);
    node->local = mat_identity();
    node->world = mat_identity();
    node->mesh = mesh_empty();
    node->texture = (texture_t){ .id = 0, .width_px = 0, .height_px = 0 };
    node->material = (scene_material_t){ .tint = vec_make(1, 1, 1) };
    node->visible = false;
}

static scene_status_t scene_validate(const scene_t *scene, size_t node)
{
    if (scene == NULL)
        return SCENE_ERR_ARG;
    if (node >= scene->count || !scene->nodes[node].occupied)
        return SCENE_ERR_BOUNDS;
    return SCENE_OK;
}

static void scene_trim_slots(scene_t *scene)
{
    assert(scene != NULL && scene->count <= SCENE_MAX_NODES);
    while (scene->count > 0 && !scene->nodes[scene->count - 1].occupied)
        scene->count--;
}

static void scene_write_position(scene_t *scene, size_t node, vec3_t position)
{
    assert(node < scene->count);
    scene->nodes[node].position = position;
}

static void scene_write_euler(scene_t *scene, size_t node, vec3_t euler_rad)
{
    assert(node < scene->count);
    scene->nodes[node].rotation = quat_from_euler(euler_rad);
}

static void scene_write_scale(scene_t *scene, size_t node, vec3_t scale)
{
    assert(node < scene->count);
    scene->nodes[node].scale = scale;
}

static void scene_present_slot(scene_t *view, size_t idx, const scene_node_t *source, float alpha)
{
    assert(view != NULL && idx < view->count);
    assert(source != NULL && alpha >= 0 && alpha <= 1);
    scene_node_t *node = &view->nodes[idx];
    if (!source->occupied) {
        node->occupied = false;
        return;
    }
    *node = *source;
    if (node->previous.valid)
        scene_blend_node(node, alpha);
    scene_compose(view, idx);
}

static void scene_compose(scene_t *scene, size_t idx)
{
    assert(scene != NULL);
    assert(idx < scene->count);
    scene_node_t *node = &scene->nodes[idx];
    if (node->pose == SCENE_POSE_TRS)
        node->local = scene_local_trs(node);
    if (nn_is_none(node->parent)) {
        node->world = node->local;
        return;
    }
    assert(node->parent < idx);
    node->world = mat_mul(scene->nodes[node->parent].world, node->local);
}

static mat4_t scene_local_trs(const scene_node_t *node)
{
    assert(node != NULL && node->pose == SCENE_POSE_TRS);
    const float scale[SCENE_BASIS_AXES] = {node->scale.x, node->scale.y, node->scale.z};
    mat4_t local = quat_matrix(node->rotation);
    for (size_t axis = 0; axis < SCENE_BASIS_AXES; axis++) {
        for (size_t row = 0; row < SCENE_BASIS_AXES; row++)
            local.m[axis * MAT_ORDER + row] *= scale[axis];
    }
    return mat_replace_translation(local, node->position);
}

static void scene_blend_node(scene_node_t *node, float alpha)
{
    assert(node != NULL && node->previous.valid);
    scene_history_t previous = node->previous;
    node->position = vec_add(previous.position,
                             vec_scale(vec_sub(node->position, previous.position), alpha));
    node->scale = vec_add(previous.scale, vec_scale(vec_sub(node->scale, previous.scale), alpha));
    node->rotation = quat_nlerp(previous.rotation, node->rotation, alpha);
}

static scene_status_t scene_validate_out(const void *out)
{
    if (out == NULL)
        return SCENE_ERR_ARG;
    return SCENE_OK;
}
