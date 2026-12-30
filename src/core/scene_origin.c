/* Keep large absolute coordinates in doubles and the scene near its local origin. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "nn3d/scene.h"

/* Compute a relative position in double precision before any narrowing. */
static scene_point_t scene_difference(scene_point_t point, scene_point_t origin);

/* Reject nonfinite coordinates and overflow before conversion to local floats. */
static bool scene_narrow(vec3_t *out, scene_point_t value);

/* Apply one offset without adding small local coordinates to a large absolute point. */
static bool scene_offset(vec3_t *out, vec3_t position, scene_point_t delta);

/* Preserve affine manual bases, TRS positions and valid history in one coordinate frame. */
static bool scene_shift_root(scene_node_t *node, scene_point_t delta, bool apply);

/* A translation-only column edit requires an affine bottom row. */
static bool scene_is_affine(mat4_t local);

scene_status_t scene_to_local(const scene_t *scene, vec3_t *out, scene_point_t absolute)
{
    if (!scene || !out)
        return SCENE_ERR_ARG;
    scene_point_t local = scene_difference(absolute, scene->origin);
    return scene_narrow(out, local) ? SCENE_OK : SCENE_ERR_ARG;
}

scene_status_t scene_to_absolute(const scene_t *scene, scene_point_t *out, vec3_t local)
{
    if (!scene || !out)
        return SCENE_ERR_ARG;
    scene_point_t absolute = {
        scene->origin.x + local.x,
        scene->origin.y + local.y,
        scene->origin.z + local.z
    };
    if (!isfinite(absolute.x) || !isfinite(absolute.y) || !isfinite(absolute.z))
        return SCENE_ERR_ARG;
    *out = absolute;
    return SCENE_OK;
}

scene_status_t scene_rebase(scene_t *scene, scene_point_t origin)
{
    if (!scene)
        return SCENE_ERR_ARG;
    scene_point_t delta = scene_difference(scene->origin, origin);
    if (!isfinite(delta.x) || !isfinite(delta.y) || !isfinite(delta.z))
        return SCENE_ERR_ARG;
    /* Validate every root before committing any edits, without a graph-sized scratch copy. */
    for (int apply = 0; apply <= 1; ++apply) {
        for (size_t i = 0; i < scene->count; ++i) {
            scene_node_t *node = &scene->nodes[i];
            if (!node->occupied || node->parent != NN_NONE)
                continue;
            if (!scene_shift_root(node, delta, apply != 0))
                return SCENE_ERR_ARG;
        }
    }
    scene->origin = origin;
    scene_update(scene);
    return SCENE_OK;
}

scene_status_t scene_center_xz(scene_t *scene, vec3_t *out, scene_point_t absolute,
                               double cell_m)
{
    if (!scene || !out || !isfinite(cell_m) || cell_m <= 0)
        return SCENE_ERR_ARG;
    scene_point_t origin = scene->origin;
    scene_point_t offset = scene_difference(absolute, origin);
    bool move = fabs(offset.x) > cell_m || fabs(offset.z) > cell_m;
    if (move) {
        origin.x = round(absolute.x / cell_m) * cell_m;
        origin.z = round(absolute.z / cell_m) * cell_m;
        offset = scene_difference(absolute, origin);
    }
    vec3_t local;
    if (!scene_narrow(&local, offset) || (move && scene_rebase(scene, origin) != SCENE_OK))
        return SCENE_ERR_ARG;
    *out = local;
    return SCENE_OK;
}

static scene_point_t scene_difference(scene_point_t point, scene_point_t origin)
{
    return (scene_point_t){point.x - origin.x, point.y - origin.y, point.z - origin.z};
}

static bool scene_narrow(vec3_t *out, scene_point_t value)
{
    assert(out);
    if (!(fabs(value.x) <= FLT_MAX && fabs(value.y) <= FLT_MAX && fabs(value.z) <= FLT_MAX))
        return false;
    *out = vec_make((float)value.x, (float)value.y, (float)value.z);
    return true;
}

static bool scene_offset(vec3_t *out, vec3_t position, scene_point_t delta)
{
    assert(out);
    scene_point_t value = {delta.x + position.x, delta.y + position.y, delta.z + position.z};
    return scene_narrow(out, value);
}

static bool scene_shift_root(scene_node_t *node, scene_point_t delta, bool apply)
{
    assert(node && node->parent == NN_NONE);
    vec3_t current;
    vec3_t previous = {0};
    vec3_t manual = {0};
    if (!scene_offset(&current, node->position, delta))
        return false;
    if (node->previous.valid && !scene_offset(&previous, node->previous.position, delta))
        return false;
    if (node->pose == SCENE_POSE_MANUAL &&
        (!scene_is_affine(node->local) ||
         !scene_offset(&manual, mat_translation(node->local), delta)))
        return false;
    if (apply) {
        node->position = current;
        if (node->previous.valid)
            node->previous.position = previous;
        if (node->pose == SCENE_POSE_MANUAL)
            node->local = mat_replace_translation(node->local, manual);
    }
    return true;
}

static bool scene_is_affine(mat4_t local)
{
    for (size_t i = MAT_ORDER - 1; i < MAT_FLOATS - 1; i += MAT_ORDER) {
        if (local.m[i] != 0)
            return false;
    }
    return local.m[MAT_FLOATS - 1] == 1;
}
