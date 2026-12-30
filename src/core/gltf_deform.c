/* gltf_deform.c samples weight clips into poses for deformation in local space. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "gltf_import.h"
#include "gltf_morph.h"

enum { GLTF_BISECT = 2 };

/* True for a nonempty pose containing only finite weights. */
static bool gltf_is_pose(const gltf_morph_pose_t *pose);

/* Find the last key at or before time or return the first key for earlier times. */
static size_t gltf_lower_key(const gltf_morph_track_t *track, double time_s);

/* Accumulate a single target into separate writable vertices. */
static void gltf_add_target(mesh_vertex_t *out, size_t count, const gltf_delta_t *target,
                             float weight);

/* Reject nonfinite positions or unusable normal and tangent directions. */
static gltf_status_t gltf_finish_vertex(mesh_vertex_t *vertex, bool authored_tangent);

gltf_status_t gltf_morph_sample(const gltf_asset_t *asset, gltf_morph_pose_t *out,
                                gltf_morph_cursor_t cursor)
{
    if (!asset || !asset->morph || !out || !isfinite(cursor.time_s))
        return GLTF_ERR_ARG;
    const gltf_morph_t *morph = asset->morph;
    if (cursor.clip == NN_NONE) {
        *out = morph->rest;
        return GLTF_OK;
    }
    if (cursor.clip >= asset->info.morph_clips)
        return GLTF_ERR_ARG;
    const gltf_morph_track_t *track = &morph->tracks[cursor.clip];
    assert(track->count && track->keys);
    double duration = track->keys[track->count - 1].time_s;
    double time_s = cursor.time_s;
    if (cursor.loop && duration > 0) {
        time_s = fmod(time_s, duration);
        if (time_s < 0)
            time_s += duration;
    }
    size_t index = gltf_lower_key(track, time_s);
    const gltf_morph_key_t *key = &track->keys[index];
    if (track->step || index + 1 == track->count || time_s <= key->time_s) {
        *out = key->pose;
        return GLTF_OK;
    }
    const gltf_morph_key_t *next = key + 1;
    double span = (double)next->time_s - key->time_s;
    float mix = (float)((time_s - key->time_s) / span);
    return gltf_morph_blend(out, &key->pose, &next->pose, mix);
}

gltf_status_t gltf_morph_blend(gltf_morph_pose_t *out, const gltf_morph_pose_t *a,
                               const gltf_morph_pose_t *b, float mix)
{
    if (!out || !gltf_is_pose(a) || !gltf_is_pose(b) || a->count != b->count ||
        !isfinite(mix) || mix < 0 || mix > 1)
        return GLTF_ERR_ARG;
    gltf_morph_pose_t result = {.count = a->count};
    for (size_t i = 0; i < a->count; i++) {
        double from = (1.0 - mix) * a->weights[i];
        result.weights[i] = (float)(from + (double)mix * b->weights[i]);
    }
    *out = result;
    return GLTF_OK;
}

gltf_status_t gltf_morph_deform(const gltf_asset_t *asset, mesh_vertex_t *out, size_t capacity,
                                const gltf_morph_pose_t *pose)
{
    if (!asset || !asset->morph || !out || !gltf_is_pose(pose) ||
        asset->info.morph_targets != pose->count)
        return GLTF_ERR_ARG;
    const gltf_morph_t *morph = asset->morph;
    gltf_mesh_t mesh = asset->meshes[0];
    size_t count = mesh.cpu.vertex_count;
    if (out == mesh.cpu.vertices)
        return GLTF_ERR_ARG;
    if (capacity < count)
        return GLTF_ERR_CAPACITY;
    mesh.cpu.vertices = out;
    memcpy(out, morph->base, count * sizeof(*out));
    for (size_t i = 0; i < pose->count; i++) {
        if (pose->weights[i] != 0)
            gltf_add_target(out, count, morph->deltas + i * count, pose->weights[i]);
    }
    GLTF_TRY(gltf_complete_frame(&mesh, mesh.per_corner, !morph->authored_tangent));
    for (size_t i = 0; i < count; i++)
        GLTF_TRY(gltf_finish_vertex(&out[i], morph->authored_tangent));
    return GLTF_OK;
}

static bool gltf_is_pose(const gltf_morph_pose_t *pose)
{
    if (!pose || !pose->count || pose->count > GLTF_MORPH_TARGETS)
        return false;
    for (size_t i = 0; i < pose->count; i++) {
        if (!isfinite(pose->weights[i]))
            return false;
    }
    return true;
}

static size_t gltf_lower_key(const gltf_morph_track_t *track, double time_s)
{
    assert(track && track->keys && track->count);
    assert(isfinite(time_s));
    size_t lower = 0;
    size_t upper = track->count;
    while (lower + 1 < upper) {
        size_t middle = lower + (upper - lower) / GLTF_BISECT;
        if (time_s < track->keys[middle].time_s)
            upper = middle;
        else
            lower = middle;
    }
    return lower;
}

static void gltf_add_target(mesh_vertex_t *out, size_t count, const gltf_delta_t *target,
                             float weight)
{
    assert(out && count && target);
    assert(isfinite(weight));
    for (size_t i = 0; i < count; i++) {
        out[i].px += weight * target[i].position.x;
        out[i].py += weight * target[i].position.y;
        out[i].pz += weight * target[i].position.z;
        out[i].nx += weight * target[i].normal.x;
        out[i].ny += weight * target[i].normal.y;
        out[i].nz += weight * target[i].normal.z;
        out[i].tangent.x += weight * target[i].tangent.x;
        out[i].tangent.y += weight * target[i].tangent.y;
        out[i].tangent.z += weight * target[i].tangent.z;
    }
}

static gltf_status_t gltf_finish_vertex(mesh_vertex_t *vertex, bool authored_tangent)
{
    assert(vertex);
    vec3_t position = vec_make(vertex->px, vertex->py, vertex->pz);
    if (!isfinite(vec_dot(position, position)))
        return GLTF_ERR_FORMAT;
    vec3_t normal = vec_normalize(vec_make(vertex->nx, vertex->ny, vertex->nz));
    if (!(vec_length(normal) > 0))
        return GLTF_ERR_FORMAT;
    vertex->nx = normal.x;
    vertex->ny = normal.y;
    vertex->nz = normal.z;
    if (!authored_tangent)
        return GLTF_OK;
    mesh_tangent_t *frame = &vertex->tangent;
    vec3_t tangent = vec_make(frame->x, frame->y, frame->z);
    vec3_t projected = vec_sub(tangent, vec_scale(normal, vec_dot(normal, tangent)));
    vec3_t unit = vec_normalize(projected);
    if (!(vec_length(unit) > 0))
        return GLTF_ERR_FORMAT;
    *frame = (mesh_tangent_t){.x = unit.x, .y = unit.y, .z = unit.z, .w = frame->w};
    return GLTF_OK;
}
