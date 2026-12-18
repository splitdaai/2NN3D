/* gltf_skin.c: map glTF node and skin indices into a parent-first palette. */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "gltf_import.h"

typedef struct {
    gltf_target_t *targets;
    uint16_t *slots;
    size_t slot_count;
    size_t mesh_node;
} gltf_skin_map_t;

typedef struct {
    const cgltf_accessor *joints;
    const cgltf_accessor *weights;
} gltf_streams_t;

/* Fill arrays owned by the asset before publishing its single object node. */
static gltf_status_t gltf_bind_skin(gltf_asset_t *asset, gltf_skin_map_t *map,
                                    const cgltf_data *data, size_t clip_bytes);

/* Replace the source hierarchy with one model-space drawable per primitive. */
static void gltf_publish_skin(gltf_asset_t *asset, size_t mesh_node);

/* Reuse the scene reader's validated breadth-first TRS traversal. */
static gltf_status_t gltf_index_nodes(gltf_asset_t *asset, gltf_skin_map_t *map,
                                      const cgltf_data *data);

/* Map one non-mesh node into the skeleton, including intermediate transform nodes. */
static gltf_status_t gltf_index_joint(gltf_asset_t *asset, gltf_skin_map_t *map,
                                      const gltf_node_t *node, size_t slot);

/* Reorder authored inverse binds into the same slots as animation targets. */
static gltf_status_t gltf_read_binds(gltf_asset_t *asset, gltf_skin_map_t *map,
                                     const cgltf_data *data);

/* Validate the four source influences per vertex before decoding them. */
static gltf_status_t gltf_find_streams(gltf_streams_t *out, const cgltf_primitive *part);

/* Accept normalized integer weights or unnormalized floats. */
static bool gltf_is_weight_format(const cgltf_accessor *weights);

/* Expand the weights when the normal generator has split triangles into corners. */
static gltf_status_t gltf_read_weights(gltf_mesh_t *mesh, const gltf_skin_map_t *map,
                                       const cgltf_primitive *part, size_t joint_count);

/* Decode one vertex after checking the skin-local indices. */
static gltf_status_t gltf_decode_weights(anim_weights_t *out, const gltf_skin_map_t *map,
                                         const gltf_streams_t *streams, size_t index);

gltf_status_t gltf_read_skin(gltf_asset_t *asset, const cgltf_data *data, size_t clip_bytes)
{
    assert(asset && data && data->skins_count == 1 && data->meshes_count == 1);
    size_t count = data->skins[0].joints_count;
    if (!count || count > data->nodes_count || asset->info.nodes <= 1)
        return GLTF_ERR_FORMAT;
    asset->joints = calloc(asset->info.nodes, sizeof(*asset->joints));
    if (!asset->joints)
        return GLTF_ERR_ALLOC;
    gltf_skin_map_t map = {
        .targets = calloc(data->nodes_count, sizeof(*map.targets)),
        .slots = calloc(count, sizeof(*map.slots)),
        .slot_count = count, .mesh_node = NN_NONE
    };
    gltf_status_t status = GLTF_ERR_ALLOC;
    if (map.targets && map.slots)
        status = gltf_bind_skin(asset, &map, data, clip_bytes);
    free(map.targets);
    free(map.slots);
    return status;
}

static gltf_status_t gltf_bind_skin(gltf_asset_t *asset, gltf_skin_map_t *map,
                                    const cgltf_data *data, size_t clip_bytes)
{
    assert(asset && map && data);
    gltf_status_t status = gltf_index_nodes(asset, map, data);
    if (status != GLTF_OK)
        return status;
    status = gltf_read_binds(asset, map, data);
    if (status != GLTF_OK)
        return status;
    status = gltf_read_clips(asset, data, map->targets, clip_bytes);
    if (status != GLTF_OK)
        return status;
    const cgltf_mesh *source = &data->meshes[0];
    for (size_t i = 0; i < asset->info.meshes; ++i) {
        status = gltf_read_weights(&asset->meshes[i], map, &source->primitives[i],
                                   asset->skeleton.count);
        if (status != GLTF_OK)
            return status;
    }
    gltf_publish_skin(asset, map->mesh_node);
    return GLTF_OK;
}

static void gltf_publish_skin(gltf_asset_t *asset, size_t mesh_node)
{
    assert(asset && asset->nodes && asset->info.meshes);
    assert(mesh_node < asset->info.nodes);
    /* Skin matrices already produce model-space positions. Applying the mesh
     * node's local transform again would transform the result twice. */
    gltf_node_t object = {
        .parent = NN_NONE, .pose = SCENE_POSE_TRS, .mesh_count = asset->info.meshes,
        .rotation = quat_identity(), .scale = {.x = 1, .y = 1, .z = 1}
    };
    memcpy(object.name, asset->nodes[mesh_node].name, sizeof(object.name));
    asset->nodes[0] = object;
    asset->info.nodes = 1;
    asset->info.slots = asset->info.meshes;
}

static gltf_status_t gltf_index_nodes(gltf_asset_t *asset, gltf_skin_map_t *map,
                                      const cgltf_data *data)
{
    assert(asset && map && data);
    for (size_t i = 0; i < data->nodes_count; ++i)
        map->targets[i].joint = NN_NONE;
    size_t count = 0;
    for (size_t i = 0; i < asset->info.nodes; ++i) {
        const gltf_node_t *node = &asset->nodes[i];
        const cgltf_node *source = &data->nodes[node->source_index];
        if (!source->mesh) {
            GLTF_TRY(gltf_index_joint(asset, map, node, count));
            ++count;
            continue;
        }
        if (map->mesh_node != NN_NONE || !source->skin || source->children_count)
            return GLTF_ERR_UNSUPPORTED;
        map->mesh_node = i;
    }
    if (map->mesh_node == NN_NONE || !count)
        return GLTF_ERR_FORMAT;
    return GLTF_OK;
}

static gltf_status_t gltf_index_joint(gltf_asset_t *asset, gltf_skin_map_t *map,
                                      const gltf_node_t *node, size_t slot)
{
    assert(asset && map && node && slot < asset->info.nodes);
    if (node->pose != SCENE_POSE_TRS)
        return GLTF_ERR_UNSUPPORTED;
    gltf_target_t *target = &map->targets[node->source_index];
    if (target->joint != NN_NONE)
        return GLTF_ERR_FORMAT;
    target->joint = slot;
    size_t parent = NN_NONE;
    if (node->parent != NN_NONE) {
        size_t source = asset->nodes[node->parent].source_index;
        parent = map->targets[source].joint;
    }
    asset->joints[slot] = (anim_joint_t){
        .parent = parent, .inverse_bind = mat_identity(),
        .rest = {.position = node->position, .rotation = node->rotation, .scale = node->scale}
    };
    return GLTF_OK;
}

static gltf_status_t gltf_read_binds(gltf_asset_t *asset, gltf_skin_map_t *map,
                                     const cgltf_data *data)
{
    assert(asset && map && data && asset->info.nodes > 1);
    /* The skin upload stores remapped indices in an unsigned short. */
    _Static_assert(GLTF_MAX_ITEMS <= UINT16_MAX, "joint index exceeds vertex format");
    const cgltf_skin *skin = &data->skins[0];
    const cgltf_accessor *matrices = skin->inverse_bind_matrices;
    if (matrices && (matrices->type != cgltf_type_mat4 || matrices->count < map->slot_count ||
                     matrices->component_type != cgltf_component_type_r_32f))
        return GLTF_ERR_FORMAT;
    for (size_t i = 0; i < map->slot_count; ++i) {
        size_t slot = cgltf_node_index(data, skin->joints[i]);
        gltf_target_t *target = &map->targets[slot];
        if (target->joint == NN_NONE || target->weighted)
            return GLTF_ERR_FORMAT;
        target->weighted = true;
        size_t joint = target->joint;
        map->slots[i] = (uint16_t)joint;
        float *out = asset->joints[joint].inverse_bind.m;
        if (matrices && !cgltf_accessor_read_float(matrices, i, out, MAT_FLOATS))
            return GLTF_ERR_FORMAT;
    }
    size_t count = asset->info.nodes - 1;
    anim_status_t status = anim_skeleton_init(&asset->skeleton, asset->joints, count);
    return status == ANIM_OK ? GLTF_OK : GLTF_ERR_FORMAT;
}

static gltf_status_t gltf_find_streams(gltf_streams_t *out, const cgltf_primitive *part)
{
    assert(out && part);
    const cgltf_accessor *position = cgltf_find_accessor(part, cgltf_attribute_type_position, 0);
    const cgltf_accessor *joints = cgltf_find_accessor(part, cgltf_attribute_type_joints, 0);
    const cgltf_accessor *weights = cgltf_find_accessor(part, cgltf_attribute_type_weights, 0);
    for (size_t i = 0; i < part->attributes_count; ++i) {
        cgltf_attribute_type type = part->attributes[i].type;
        bool influence = type == cgltf_attribute_type_joints ||
                         type == cgltf_attribute_type_weights;
        if (influence && part->attributes[i].index != 0)
            return GLTF_ERR_UNSUPPORTED;
    }
    if (!position || !joints || !weights || joints->type != cgltf_type_vec4 ||
        weights->type != cgltf_type_vec4 || weights->count != position->count ||
        joints->count != position->count || joints->normalized)
        return GLTF_ERR_FORMAT;
    cgltf_component_type index = joints->component_type;
    if (index != cgltf_component_type_r_8u && index != cgltf_component_type_r_16u)
        return GLTF_ERR_FORMAT;
    if (!gltf_is_weight_format(weights))
        return GLTF_ERR_FORMAT;
    out->joints = joints;
    out->weights = weights;
    return GLTF_OK;
}

static bool gltf_is_weight_format(const cgltf_accessor *weights)
{
    assert(weights);
    cgltf_component_type type = weights->component_type;
    if (weights->normalized)
        return type == cgltf_component_type_r_8u || type == cgltf_component_type_r_16u;
    return type == cgltf_component_type_r_32f;
}

static gltf_status_t gltf_read_weights(gltf_mesh_t *mesh, const gltf_skin_map_t *map,
                                       const cgltf_primitive *part, size_t joint_count)
{
    assert(mesh && map && part);
    gltf_streams_t streams = {0};
    gltf_status_t status = gltf_find_streams(&streams, part);
    if (status != GLTF_OK)
        return status;
    mesh->weights = calloc(mesh->cpu.vertex_count, sizeof(*mesh->weights));
    if (!mesh->weights)
        return GLTF_ERR_ALLOC;
    const cgltf_accessor *corners = mesh->per_corner ? part->indices : NULL;
    for (size_t i = 0; i < mesh->cpu.vertex_count; ++i) {
        size_t source = corners ? cgltf_accessor_read_index(corners, i) : i;
        anim_weights_t *weights = &mesh->weights[i];
        status = gltf_decode_weights(weights, map, &streams, source);
        if (status != GLTF_OK)
            return status;
        if (anim_normalize_weights(weights, joint_count) != ANIM_OK)
            return GLTF_ERR_FORMAT;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_decode_weights(anim_weights_t *out, const gltf_skin_map_t *map,
                                         const gltf_streams_t *streams, size_t index)
{
    assert(out && map && streams);
    cgltf_uint slots[ANIM_INFLUENCES] = {0};
    const cgltf_accessor *joints = streams->joints;
    if (index >= joints->count)
        return GLTF_ERR_FORMAT;
    if (!cgltf_accessor_read_uint(joints, index, slots, ANIM_INFLUENCES))
        return GLTF_ERR_FORMAT;
    if (!cgltf_accessor_read_float(streams->weights, index, out->weights, ANIM_INFLUENCES))
        return GLTF_ERR_FORMAT;
    for (size_t i = 0; i < ANIM_INFLUENCES; ++i) {
        if (slots[i] >= map->slot_count)
            return GLTF_ERR_FORMAT;
        out->joints[i] = map->slots[slots[i]];
    }
    return GLTF_OK;
}
