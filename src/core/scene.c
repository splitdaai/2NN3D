/* scene.c: owns the bounded node graph and parent-before-child world matrices. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "generation.h"
#include "scene_material.h"
#include "nn3d/id.h"
#include "nn3d/scene.h"
#include "scene_internal.h"

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define SCENE_TRY(expr)                       \
    do {                                      \
        scene_status_t scene_try_s_ = (expr); \
        if (scene_try_s_ != SCENE_OK)         \
            return scene_try_s_;              \
    } while (0)

_Static_assert(SCENE_MAX_NODES <= UINT32_MAX, "scene slots must fit the traversal index");

static const float SCENE_GRAIN_MIN_M = 0.001f;
static const float SCENE_GRAIN_MAX_M = 1024;

/* Record a local change for propagation through the parent-first sequence. */
static void scene_changed(scene_t *scene, size_t idx);

/* Append a live node to the dense traversal. A root refers to itself. */
static void scene_index(scene_t *scene, size_t idx);

/* Build a separate graph, optionally inheriting clean matrices from the simulation. */
static scene_status_t scene_present(const scene_t *scene, scene_t *out, float alpha, bool reuse);

/* Propagate a change from this node or its parent. Returns true if world was rebuilt. */
static bool scene_refresh(scene_t *scene, size_t idx);

/* True if interpolation moved the local pose away from its simulation endpoint. */
static bool scene_pose_changed(const scene_node_t *node, const scene_node_t *source);

/* Check the blend mode and its factors for both the colour and shadow passes. */
static bool scene_is_blend_valid(const scene_material_t *material);

/* Require a usable lattice spacing when procedural relief is active. */
static bool scene_is_grain_valid(scene_grain_t grain);

/* RGB radiances and colour factors must be finite and nonnegative. */
static bool scene_is_color_valid(vec3_t color);

/* Emission reaches the shader as a single RGB float triplet. */
static bool scene_is_emission_valid(vec3_t color, float strength);

/* A borrowed material map is either absent or a 2D texture with dimensions. */
static bool scene_is_map_valid(texture_t map);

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

/* Check the optional limits, descending thresholds and borrowed mesh handles. */
static scene_status_t scene_validate_detail(const scene_detail_t *detail);

/* Validate a complete error ladder even when none of its finer meshes is present. */
static scene_status_t scene_validate_cache(const scene_detail_t *detail);

/* Zeroes a new node and records its parent. */
static void scene_clear_node(scene_node_t *node, size_t parent);

/* Reuse the local matrix for inherited changes. */
static void scene_compose(scene_t *scene, size_t idx, bool local);

/* Writes the local translation. */
static void scene_write_position(scene_t *scene, size_t node, vec3_t position);

/* Writes a normalized local quaternion. */
static void scene_write_rotation(scene_t *scene, size_t node, quat_t rotation);

/* Writes the local scale. */
static void scene_write_scale(scene_t *scene, size_t node, vec3_t scale);

scene_status_t scene_init(scene_t *scene)
{
    if (scene == NULL)
        return SCENE_ERR_ARG;
    scene->count = 0;
    scene->origin = (scene_point_t){0};
    scene->transforms.count = 0;
    scene->transforms.pending = false;
    scene->transforms.reorder = false;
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
    scene->transforms.reorder = true;
    scene_changed(scene, slot);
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
    scene->transforms.reorder = true;
    scene->transforms.pending = true;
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
    scene_write_rotation(scene, node, quat_from_euler(euler_rad));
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
    scene_write_rotation(scene, node, rotation);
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
    if (scene->nodes[node].pose != pose) {
        scene_changed(scene, node);
        scene->nodes[node].previous.valid = false;
    }
    scene->nodes[node].pose = pose;
    return SCENE_OK;
}

scene_status_t scene_set_local(scene_t *scene, size_t node, mat4_t local)
{
    SCENE_TRY(scene_validate(scene, node));
    if (scene->nodes[node].pose != SCENE_POSE_MANUAL ||
        memcmp(&scene->nodes[node].local, &local, sizeof(local)))
        scene_changed(scene, node);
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
    if (scene->nodes[node].parent != parent) {
        scene_changed(scene, node);
        scene->transforms.reorder = true;
        scene->nodes[node].previous.valid = false;
    }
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

scene_material_t scene_material_default(void)
{
    return (scene_material_t){
        .tint = {1, 1, 1}, .ggx = true, .roughness = 1, .normal_scale = 1
    };
}

scene_status_t scene_set_material(scene_t *scene, size_t node, scene_material_t material)
{
    SCENE_TRY(scene_validate(scene, node));
    if (!scene_is_material_valid(&material))
        return SCENE_ERR_ARG;
    scene->nodes[node].material = material;
    return SCENE_OK;
}

bool scene_has_valid_lod_range(const scene_detail_t *detail)
{
    return detail && detail->count < SCENE_MAX_LODS && detail->finest <= detail->count;
}

float scene_repeat_extent(const scene_repeat_t *repeat)
{
    assert(repeat);
    if (!repeat->count)
        return 0;
#ifdef NN3D_NO_INSTANCES
    return -1;
#else
    if (repeat->count == 1 || repeat->count > SCENE_MAX_REPEATS ||
        !isfinite(repeat->speed_rad_s) || !isfinite(repeat->stride_rad))
        return -1;
    float last = (float)(repeat->count - 1);
    float extent = last * vec_length(repeat->step_m) + vec_length(repeat->excursion_m);
    return isfinite(extent) ? extent : -1;
#endif
}

scene_status_t scene_set_detail(scene_t *scene, size_t node, const scene_detail_t *detail)
{
    SCENE_TRY(scene_validate(scene, node));
    SCENE_TRY(scene_validate_detail(detail));
    if (detail && detail->cache) {
        mesh_t coarse = scene->nodes[node].mesh;
        if (!mesh_is_live(coarse) || coarse.index_count <= 0 ||
            !isfinite(coarse.radius_m) || coarse.radius_m < 0 ||
            coarse.radius_m > detail->radius_m)
            return SCENE_ERR_ARG;
    }
    assert(node < scene->count);
    assert(!detail || detail->finest <= detail->count);
    scene->nodes[node].detail = detail;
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
    scene->transforms.count = 0;
    for (size_t idx = 0; idx < scene->count; idx++) {
        if (scene->nodes[idx].occupied) {
            scene_index(scene, idx);
            scene_compose(scene, idx, true);
            scene->transforms.changed[idx] = false;
        }
    }
    scene->transforms.pending = false;
    scene->transforms.reorder = false;
}

size_t scene_update_changed(scene_t *scene)
{
    assert(scene && scene->count <= SCENE_MAX_NODES);
    scene_transforms_t *cache = &scene->transforms;
    if (!cache->pending)
        return 0;
    if (cache->reorder) {
        cache->count = 0;
        for (size_t idx = 0; idx < scene->count; ++idx) {
            if (scene->nodes[idx].occupied)
                scene_index(scene, idx);
        }
        cache->reorder = false;
    }
    size_t rebuilt = 0;
    for (size_t i = 0; i < cache->count; ++i)
        rebuilt += scene_refresh(scene, cache->slots[i]);
    memset(cache->changed, 0, scene->count * sizeof(cache->changed[0]));
    cache->pending = false;
    return rebuilt;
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
    return scene_present(scene, out, alpha, false);
}

scene_status_t scene_interpolate_changed(const scene_t *scene, scene_t *out, float alpha)
{
    return scene_present(scene, out, alpha, true);
}

scene_status_t scene_present_root(scene_t *view, nn_ref_t *root, vec3_t position)
{
    if (!view || !root)
        return SCENE_ERR_ARG;
    size_t slot = view->count;
    if (slot >= SCENE_MAX_NODES)
        return SCENE_ERR_FULL;
    if (root->slot < slot && view->nodes[root->slot].occupied &&
        view->nodes[root->slot].generation == root->generation)
        return SCENE_ERR_ARG;
    uint64_t generation = root->generation;
    if (root->slot != slot || !generation)
        generation = nn_issue_generation();
    if (!generation)
        return SCENE_ERR_GENERATIONS;
    scene_node_t *node = &view->nodes[slot];
    scene_clear_node(node, NN_NONE);
    node->generation = generation;
    node->position = position;
    view->count++;
    scene_compose(view, slot, true);
    view->transforms.changed[slot] = false;
    if (!view->transforms.reorder)
        scene_index(view, slot);
    *root = (nn_ref_t){.slot = slot, .generation = generation};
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
    node->material = scene_material_default();
    node->detail = NULL;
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
    if (memcmp(&scene->nodes[node].position, &position, sizeof(position)))
        scene_changed(scene, node);
    scene->nodes[node].position = position;
}

static void scene_write_rotation(scene_t *scene, size_t node, quat_t rotation)
{
    assert(node < scene->count);
    if (memcmp(&scene->nodes[node].rotation, &rotation, sizeof(rotation)))
        scene_changed(scene, node);
    scene->nodes[node].rotation = rotation;
}

static void scene_write_scale(scene_t *scene, size_t node, vec3_t scale)
{
    assert(node < scene->count);
    if (memcmp(&scene->nodes[node].scale, &scale, sizeof(scale)))
        scene_changed(scene, node);
    scene->nodes[node].scale = scale;
}

static void scene_changed(scene_t *scene, size_t idx)
{
    assert(scene && idx < SCENE_MAX_NODES);
    scene->transforms.changed[idx] = true;
    scene->transforms.pending = true;
}

static void scene_index(scene_t *scene, size_t idx)
{
    assert(scene && idx < scene->count && scene->nodes[idx].occupied);
    scene_transforms_t *cache = &scene->transforms;
    size_t parent = scene->nodes[idx].parent;
    assert(parent == NN_NONE || parent < idx);
    cache->slots[cache->count++] = (uint32_t)idx;
    cache->parent[idx] = (uint32_t)(parent == NN_NONE ? idx : parent);
}

static scene_status_t scene_present(const scene_t *scene, scene_t *out, float alpha, bool reuse)
{
    if (scene == NULL || out == NULL || scene == out || !(alpha >= 0 && alpha <= 1))
        return SCENE_ERR_ARG;
    out->count = scene->count;
    out->origin = scene->origin;
    scene_transforms_t *cache = &out->transforms;
    cache->count = 0;
    cache->pending = false;
    cache->reorder = false;
    for (size_t idx = 0; idx < out->count; idx++) {
        const scene_node_t *source = &scene->nodes[idx];
        if (!source->occupied) {
            out->nodes[idx].occupied = false;
            continue;
        }
        scene_node_t *node = &out->nodes[idx];
        *node = *source;
        scene_index(out, idx);
        if (node->previous.valid)
            scene_blend_node(node, alpha);
        cache->changed[idx] = !reuse || scene->transforms.changed[idx] ||
                              (node->previous.valid && scene_pose_changed(node, source));
        scene_refresh(out, idx);
    }
    memset(cache->changed, 0, out->count * sizeof(cache->changed[0]));
    return SCENE_OK;
}

static bool scene_refresh(scene_t *scene, size_t idx)
{
    assert(scene && idx < scene->count);
    scene_transforms_t *cache = &scene->transforms;
    bool local = cache->changed[idx];
    if (!local && !cache->changed[cache->parent[idx]])
        return false;
    scene_compose(scene, idx, local);
    cache->changed[idx] = true;
    return true;
}

static bool scene_pose_changed(const scene_node_t *node, const scene_node_t *source)
{
    assert(node && source);
    return memcmp(&node->position, &source->position, sizeof(node->position)) ||
           memcmp(&node->rotation, &source->rotation, sizeof(node->rotation)) ||
           memcmp(&node->scale, &source->scale, sizeof(node->scale));
}

static void scene_compose(scene_t *scene, size_t idx, bool local)
{
    assert(scene != NULL);
    assert(idx < scene->count);
    scene_node_t *node = &scene->nodes[idx];
    if (local && node->pose == SCENE_POSE_TRS)
        node->local = quat_matrix_trs(node->position, node->rotation, node->scale);
    if (nn_is_none(node->parent)) {
        node->world = node->local;
        return;
    }
    assert(node->parent < idx);
    node->world = mat_mul(scene->nodes[node->parent].world, node->local);
}

bool scene_is_unit_factor(float value)
{
    return value >= 0 && value <= 1;
}

bool scene_is_material_valid(const scene_material_t *material)
{
    return material != NULL && scene_is_blend_valid(material) &&
           scene_is_grain_valid(material->grain) &&
           (!material->override_surface || surface_response_is_valid(material->surface)) &&
           isfinite(material->fog_per_m) && material->fog_per_m >= 0 &&
           scene_is_unit_factor(material->metallic) && scene_is_unit_factor(material->roughness) &&
           isfinite(material->normal_scale) && scene_is_color_valid(material->tint) &&
           scene_is_emission_valid(material->emissive, material->emissive_strength) &&
           scene_is_unit_factor(material->clearcoat) &&
           scene_is_unit_factor(material->clearcoat_roughness) &&
           scene_is_unit_factor(material->transmission) &&
           scene_is_unit_factor(material->occlusion_strength) &&
           scene_is_map_valid(material->metallic_roughness) &&
           scene_is_map_valid(material->normal_map) && scene_is_map_valid(material->emissive_map);
}

static bool scene_is_blend_valid(const scene_material_t *material)
{
    assert(material);
    return material->blend >= SCENE_OPAQUE && material->blend <= SCENE_BLENDED &&
           scene_is_unit_factor(material->opacity) && scene_is_unit_factor(material->cutoff);
}

static bool scene_is_grain_valid(scene_grain_t grain)
{
    if (grain.cell_m == 0)
        return grain.strength == 0;
    return grain.cell_m >= SCENE_GRAIN_MIN_M && grain.cell_m <= SCENE_GRAIN_MAX_M &&
           scene_is_unit_factor(grain.strength);
}

static bool scene_is_color_valid(vec3_t color)
{
    return isfinite(color.x) && color.x >= 0 && isfinite(color.y) && color.y >= 0 &&
           isfinite(color.z) && color.z >= 0;
}

static bool scene_is_emission_valid(vec3_t color, float strength)
{
    if (!scene_is_color_valid(color) || !isfinite(strength) || strength < 0)
        return false;
    double scale = strength;
    return scale * color.x <= FLT_MAX && scale * color.y <= FLT_MAX &&
           scale * color.z <= FLT_MAX;
}

static bool scene_is_map_valid(texture_t map)
{
    return !map.id || (map.width_px > 0 && map.height_px > 0);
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

static scene_status_t scene_validate_detail(const scene_detail_t *detail)
{
    if (!detail)
        return SCENE_OK;
    if (!scene_has_valid_lod_range(detail) || scene_repeat_extent(&detail->repeat) < 0 ||
        !isfinite(detail->max_distance_m) || detail->max_distance_m < 0 ||
        !isfinite(detail->wind_root_m) ||
        !isfinite(detail->wind_response) || detail->wind_response < 0 ||
        !isfinite(detail->min_radius_px) || detail->min_radius_px < 0)
        return SCENE_ERR_ARG;
    if (detail->cache)
        return scene_validate_cache(detail);
    float previous = INFINITY;
    for (size_t i = 0; i < detail->count; i++) {
        const scene_lod_t *lod = &detail->levels[i];
        if (!(lod->below_px > 0 && lod->below_px < previous) ||
            !mesh_is_live(lod->mesh) || lod->mesh.index_count <= 0 ||
            !isfinite(lod->mesh.radius_m) || lod->mesh.radius_m < 0)
            return SCENE_ERR_ARG;
        previous = lod->below_px;
    }
    return SCENE_OK;
}

static scene_status_t scene_validate_cache(const scene_detail_t *detail)
{
    assert(detail && detail->cache && detail->count < SCENE_MAX_LODS);
    if (!detail->count || !detail->cache->slots ||
        !isfinite(detail->radius_m) || detail->radius_m <= 0 ||
        !isfinite(detail->max_error_px) || detail->max_error_px <= 0)
        return SCENE_ERR_ARG;
    float previous = 0;
    for (size_t i = 0; i < detail->count; ++i) {
        const scene_lod_t *lod = &detail->levels[i];
        if (lod->slot >= detail->cache->count ||
            !isfinite(lod->error_m) || lod->error_m <= previous)
            return SCENE_ERR_ARG;
        float threshold = detail->max_error_px / lod->error_m;
        if (!isfinite(threshold) || threshold <= 0)
            return SCENE_ERR_ARG;
        for (size_t j = 0; j < i; ++j) {
            if (detail->levels[j].slot == lod->slot)
                return SCENE_ERR_ARG;
        }
        previous = lod->error_m;
    }
    return SCENE_OK;
}

static scene_status_t scene_validate_out(const void *out)
{
    if (out == NULL)
        return SCENE_ERR_ARG;
    return SCENE_OK;
}
