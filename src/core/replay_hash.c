/* Hashes authoritative simulation fields in a fixed byte order without struct padding. */

#include <assert.h>

#include "replay_internal.h"

#define REPLAY_FNV_OFFSET UINT64_C(14695981039346656037)
#define REPLAY_FNV_PRIME UINT64_C(1099511628211)
enum { REPLAY_OCTET_BITS = 8 };

/* Checks world and scene bounds before either slot array is accessed. */
static bool replay_is_hashable(const physics_world_t *world);

/* Hashes all bodies and the selected local transforms. A NULL mask includes every live node. */
static replay_status_t replay_digest(const physics_world_t *world, uint64_t *out_hash,
                                     const bool *selected);

/* Mixes one octet into the running FNV-1a hash. */
static uint64_t replay_hash_byte(uint64_t hash, uint8_t byte);

/* Mixes the four little-endian octets of a float. */
static uint64_t replay_hash_float(uint64_t hash, float value);

/* Mixes X, Y, Z in order. */
static uint64_t replay_hash_vec(uint64_t hash, vec3_t value);

/* Mixes quaternion X, Y, Z, W in order. */
static uint64_t replay_hash_rotation(uint64_t hash, quat_t rotation);

/* Mixes the active pose of a borrowed live node. Manual poses use the entire matrix. */
static uint64_t replay_hash_pose(uint64_t hash, const scene_node_t *node);

/* Mixes the full local transform of a borrowed live node, including its pose tag. */
static uint64_t replay_hash_node(uint64_t hash, const scene_node_t *node);

replay_status_t replay_hash(const physics_world_t *world, uint64_t *out_hash)
{
    if (out_hash == NULL || !replay_is_hashable(world))
        return REPLAY_ERR_ARG;
    return replay_digest(world, out_hash, NULL);
}

replay_status_t replay_hash_nodes(const physics_world_t *world, uint64_t *out_hash,
                                  const nn_ref_t *nodes, size_t count)
{
    if (out_hash == NULL || !replay_is_hashable(world) || count > SCENE_MAX_NODES ||
        (nodes == NULL && count != 0))
        return REPLAY_ERR_ARG;
    bool selected[SCENE_MAX_NODES] = {false};
    for (size_t i = 0; i < count; i++) {
        size_t slot = 0;
        if (scene_resolve_ref(world->scene, &slot, nodes[i]) != SCENE_OK)
            return REPLAY_ERR_SCENE;
        selected[slot] = true;
    }
    return replay_digest(world, out_hash, selected);
}

static bool replay_is_hashable(const physics_world_t *world)
{
    if (world == NULL || world->scene == NULL)
        return false;
    const scene_t *scene = world->scene;
    return world->count <= PHYSICS_MAX_BODIES && scene->count <= SCENE_MAX_NODES;
}

static replay_status_t replay_digest(const physics_world_t *world, uint64_t *out_hash,
                                     const bool *selected)
{
    assert(replay_is_hashable(world) && out_hash != NULL);
    const scene_t *scene = world->scene;
    uint64_t hash = REPLAY_FNV_OFFSET;
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied)
            continue;
        size_t slot = 0;
        if (scene_resolve_ref(scene, &slot, body->node) != SCENE_OK)
            return REPLAY_ERR_SCENE;
        hash = replay_hash_pose(hash, &scene->nodes[slot]);
        hash = replay_hash_vec(hash, body->velocity_mps);
        hash = replay_hash_byte(hash, body->on_ground ? 1 : 0);
    }
    for (size_t i = 0; i < scene->count; i++) {
        if (scene->nodes[i].occupied && (selected == NULL || selected[i]))
            hash = replay_hash_node(hash, &scene->nodes[i]);
    }
    *out_hash = hash;
    return REPLAY_OK;
}

static uint64_t replay_hash_byte(uint64_t hash, uint8_t byte)
{
    return (hash ^ byte) * REPLAY_FNV_PRIME;
}

static uint64_t replay_hash_float(uint64_t hash, float value)
{
    uint32_t bits = replay_float_bits(value);
    for (size_t i = 0; i < sizeof(bits); i++) {
        hash = replay_hash_byte(hash, (uint8_t)bits);
        bits >>= REPLAY_OCTET_BITS;
    }
    return hash;
}

static uint64_t replay_hash_vec(uint64_t hash, vec3_t value)
{
    hash = replay_hash_float(hash, value.x);
    hash = replay_hash_float(hash, value.y);
    return replay_hash_float(hash, value.z);
}

static uint64_t replay_hash_rotation(uint64_t hash, quat_t rotation)
{
    return replay_hash_float(replay_hash_vec(hash, rotation.imaginary), rotation.w);
}

static uint64_t replay_hash_pose(uint64_t hash, const scene_node_t *node)
{
    assert(node != NULL && node->occupied);
    if (node->pose == SCENE_POSE_MANUAL) {
        for (size_t i = 0; i < MAT_FLOATS; i++) {
            hash = replay_hash_float(hash, node->local.m[i]);
        }
        return hash;
    }
    return replay_hash_rotation(replay_hash_vec(hash, node->position), node->rotation);
}

static uint64_t replay_hash_node(uint64_t hash, const scene_node_t *node)
{
    assert(node != NULL && node->occupied);
    hash = replay_hash_byte(hash, (uint8_t)node->pose);
    hash = replay_hash_pose(hash, node);
    return node->pose == SCENE_POSE_MANUAL ? hash : replay_hash_vec(hash, node->scale);
}
