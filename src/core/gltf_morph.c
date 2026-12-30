/* gltf_morph.c owns import of dense shape deltas and weight animation. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "gltf_import.h"
#include "gltf_morph.h"

/* Resolve one morphable object. Reject ambiguous instances or mixed animation layouts. */
static gltf_status_t gltf_find_object(const cgltf_node **out, const cgltf_data *data);

/* Resolve the node override or mesh defaults. Missing weights default to zero. */
static gltf_status_t gltf_read_rest(gltf_morph_pose_t *out, const cgltf_node *object);

/* Reserve the extra default pose buffer plus all expanded target data. */
static gltf_status_t gltf_read_targets(gltf_morph_t *morph, size_t *remaining,
                                        const gltf_mesh_t *mesh, const cgltf_primitive *part);

/* Decode one nonempty target, rejecting repeated or unsupported attributes. */
static gltf_status_t gltf_read_target(gltf_delta_t *out, const gltf_mesh_t *mesh,
                                       const cgltf_primitive *part, size_t target);

/* Copy one floating-point VEC3 attribute in emitted vertex order. */
static gltf_status_t gltf_read_deltas(gltf_delta_t *out, const gltf_mesh_t *mesh,
                                       const cgltf_primitive *part, const cgltf_attribute *attr);

/* Fill one component of one delta from a finite vector in the source attribute. */
static gltf_status_t gltf_copy_delta(gltf_delta_t *out, const cgltf_attribute *attr, size_t index);

/* Decode a clip with one weight channel for this node. */
static gltf_status_t gltf_read_track(gltf_morph_track_t *out, size_t *remaining,
                                      const cgltf_animation *clip, const cgltf_node *object);

/* True for dense scalar float values supplied by a validated accessor. */
static bool gltf_is_scalar(const cgltf_accessor *accessor);

/* Copy a finite key after the previous time, or at zero or later for the first. */
static gltf_status_t gltf_copy_key(gltf_morph_key_t *keys, size_t index, size_t count,
                                    const cgltf_animation_sampler *source);

/* Replace the base mesh with its default pose only on success. */
static gltf_status_t gltf_pose_default(gltf_asset_t *asset);

gltf_status_t gltf_read_morph(gltf_asset_t *asset, const cgltf_data *data, size_t remaining)
{
    assert(asset && data);
    const cgltf_node *object = NULL;
    gltf_status_t status = gltf_find_object(&object, data);
    if (status != GLTF_OK || !object)
        return status;
    const cgltf_mesh *source = object->mesh;
    gltf_morph_t *morph = calloc(1, sizeof(*morph));
    if (!morph)
        return GLTF_ERR_ALLOC;
    asset->morph = morph;
    status = gltf_read_rest(&morph->rest, object);
    if (status != GLTF_OK)
        return status;
    asset->info.morph_targets = morph->rest.count;
    status = gltf_read_targets(morph, &remaining, asset->meshes, source->primitives);
    if (status != GLTF_OK)
        return status;
    if (data->animations_count) {
        morph->tracks = calloc(data->animations_count, sizeof(*morph->tracks));
        if (!morph->tracks)
            return GLTF_ERR_ALLOC;
        asset->info.morph_clips = data->animations_count;
    }
    for (size_t i = 0; i < data->animations_count; i++) {
        status = gltf_read_track(&morph->tracks[i], &remaining, &data->animations[i], object);
        if (status != GLTF_OK)
            return status;
    }
    return gltf_pose_default(asset);
}

void gltf_free_morph(gltf_asset_t *asset)
{
    assert(asset);
    gltf_morph_t *morph = asset->morph;
    if (!morph)
        return;
    for (size_t i = 0; i < asset->info.morph_clips; i++)
        free(morph->tracks[i].keys);
    free(morph->tracks);
    free(morph->deltas);
    free(morph->base);
    free(morph);
}

static gltf_status_t gltf_find_object(const cgltf_node **out, const cgltf_data *data)
{
    assert(out && !*out && data);
    bool found = false;
    for (size_t i = 0; i < data->meshes_count; i++) {
        const cgltf_mesh *mesh = &data->meshes[i];
        assert(mesh->primitives_count);
        if (mesh->primitives[0].targets_count)
            found = true;
    }
    if (!found)
        return data->animations_count && !data->skins_count ? GLTF_ERR_UNSUPPORTED : GLTF_OK;
    if (data->skins_count || data->meshes_count != 1 || data->meshes[0].primitives_count != 1)
        return GLTF_ERR_UNSUPPORTED;
    for (size_t i = 0; i < data->nodes_count; i++) {
        if (!data->nodes[i].mesh)
            continue;
        if (*out)
            return GLTF_ERR_UNSUPPORTED;
        *out = &data->nodes[i];
    }
    return *out ? GLTF_OK : GLTF_ERR_UNSUPPORTED;
}

static gltf_status_t gltf_read_rest(gltf_morph_pose_t *out, const cgltf_node *object)
{
    assert(out && object && object->mesh);
    const cgltf_mesh *mesh = object->mesh;
    size_t count = mesh->primitives[0].targets_count;
    assert(count && count <= GLTF_MORPH_TARGETS);
    out->count = count;
    for (size_t i = 0; i < count; i++) {
        float weight = mesh->weights ? mesh->weights[i] : 0;
        if (!isfinite(weight))
            return GLTF_ERR_FORMAT;
        if (object->weights)
            weight = object->weights[i];
        if (!isfinite(weight))
            return GLTF_ERR_FORMAT;
        out->weights[i] = weight;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_read_targets(gltf_morph_t *morph, size_t *remaining,
                                        const gltf_mesh_t *mesh, const cgltf_primitive *part)
{
    assert(morph && remaining && mesh && part);
    size_t count = mesh->cpu.vertex_count;
    assert(count && part->targets_count <= GLTF_MORPH_TARGETS);
    size_t stride = sizeof(*morph->base) + part->targets_count * sizeof(*morph->deltas);
    gltf_status_t status = gltf_charge_bytes(remaining, count, stride);
    if (status != GLTF_OK)
        return status;
    morph->authored_tangent = cgltf_find_accessor(part, cgltf_attribute_type_tangent, 0) != NULL;
    morph->deltas = calloc(count * part->targets_count, sizeof(*morph->deltas));
    if (!morph->deltas)
        return GLTF_ERR_ALLOC;
    for (size_t i = 0; i < part->targets_count; i++) {
        status = gltf_read_target(morph->deltas + i * count, mesh, part, i);
        if (status != GLTF_OK)
            return status;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_read_target(gltf_delta_t *out, const gltf_mesh_t *mesh,
                                       const cgltf_primitive *part, size_t target)
{
    assert(out && mesh && part && target < part->targets_count);
    const cgltf_morph_target *source = &part->targets[target];
    if (!source->attributes_count)
        return GLTF_ERR_FORMAT;
    bool seen[cgltf_attribute_type_max_enum] = {0};
    for (size_t i = 0; i < source->attributes_count; i++) {
        const cgltf_attribute *attr = &source->attributes[i];
        cgltf_attribute_type kind = attr->type;
        if (kind != cgltf_attribute_type_position && kind != cgltf_attribute_type_normal &&
            kind != cgltf_attribute_type_tangent)
            return GLTF_ERR_UNSUPPORTED;
        if (attr->index || seen[kind] || !cgltf_find_accessor(part, kind, 0))
            return GLTF_ERR_FORMAT;
        seen[kind] = true;
        GLTF_TRY(gltf_read_deltas(out, mesh, part, attr));
    }
    return GLTF_OK;
}

static gltf_status_t gltf_read_deltas(gltf_delta_t *out, const gltf_mesh_t *mesh,
                                       const cgltf_primitive *part, const cgltf_attribute *attr)
{
    assert(out && mesh && part && attr);
    const cgltf_accessor *source = attr->data;
    if (!source || source->type != cgltf_type_vec3 || source->normalized ||
        source->component_type != cgltf_component_type_r_32f)
        return GLTF_ERR_FORMAT;
    for (size_t i = 0; i < mesh->cpu.vertex_count; i++) {
        size_t index = i;
        if (mesh->per_corner && part->indices)
            index = cgltf_accessor_read_index(part->indices, i);
        GLTF_TRY(gltf_copy_delta(&out[i], attr, index));
    }
    return GLTF_OK;
}

static gltf_status_t gltf_copy_delta(gltf_delta_t *out, const cgltf_attribute *attr, size_t index)
{
    assert(out && attr && attr->data);
    const cgltf_accessor *source = attr->data;
    float xyz[GLTF_XYZ] = {0};
    if (index >= source->count || !cgltf_accessor_read_float(source, index, xyz, GLTF_XYZ) ||
        !isfinite(xyz[0]) || !isfinite(xyz[1]) || !isfinite(xyz[GLTF_Z]))
        return GLTF_ERR_FORMAT;
    vec3_t delta = vec_make(xyz[0], xyz[1], xyz[GLTF_Z]);
    if (attr->type == cgltf_attribute_type_position)
        out->position = delta;
    else if (attr->type == cgltf_attribute_type_normal)
        out->normal = delta;
    else
        out->tangent = delta;
    return GLTF_OK;
}

static gltf_status_t gltf_read_track(gltf_morph_track_t *out, size_t *remaining,
                                      const cgltf_animation *clip, const cgltf_node *object)
{
    assert(out && remaining && clip && object);
    if (clip->channels_count != 1)
        return GLTF_ERR_UNSUPPORTED;
    const cgltf_animation_channel *channel = clip->channels;
    if (channel->target_node != object || channel->target_path != cgltf_animation_path_type_weights)
        return GLTF_ERR_UNSUPPORTED;
    const cgltf_animation_sampler *source = channel->sampler;
    if (!source || !gltf_is_scalar(source->input) || !gltf_is_scalar(source->output))
        return GLTF_ERR_FORMAT;
    out->step = source->interpolation == cgltf_interpolation_type_step;
    if (!out->step && source->interpolation != cgltf_interpolation_type_linear)
        return GLTF_ERR_UNSUPPORTED;
    const cgltf_mesh *mesh = object->mesh;
    size_t targets = mesh->primitives->targets_count;
    size_t count = source->input->count;
    if (!count || count > SIZE_MAX / targets || count * targets != source->output->count)
        return GLTF_ERR_FORMAT;
    gltf_status_t status = gltf_charge_bytes(remaining, count, sizeof(*out->keys));
    if (status != GLTF_OK)
        return status;
    out->keys = calloc(count, sizeof(*out->keys));
    if (!out->keys)
        return GLTF_ERR_ALLOC;
    out->count = count;
    for (size_t i = 0; i < count; i++) {
        status = gltf_copy_key(out->keys, i, targets, source);
        if (status != GLTF_OK)
            return status;
    }
    return GLTF_OK;
}

static bool gltf_is_scalar(const cgltf_accessor *accessor)
{
    return accessor && accessor->type == cgltf_type_scalar && !accessor->normalized &&
           accessor->component_type == cgltf_component_type_r_32f;
}

static gltf_status_t gltf_copy_key(gltf_morph_key_t *keys, size_t index, size_t count,
                                    const cgltf_animation_sampler *source)
{
    assert(keys && source && count && count <= GLTF_MORPH_TARGETS);
    gltf_morph_key_t *key = &keys[index];
    float time = 0;
    if (!cgltf_accessor_read_float(source->input, index, &time, 1) || !isfinite(time) ||
        time < 0 || (index && time <= keys[index - 1].time_s))
        return GLTF_ERR_FORMAT;
    key->time_s = time;
    key->pose.count = count;
    for (size_t i = 0; i < count; i++) {
        float *weight = &key->pose.weights[i];
        if (!cgltf_accessor_read_float(source->output, index * count + i, weight, 1) ||
            !isfinite(*weight))
            return GLTF_ERR_FORMAT;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_pose_default(gltf_asset_t *asset)
{
    assert(asset && asset->morph);
    gltf_morph_t *morph = asset->morph;
    mesh_cpu_t *cpu = &asset->meshes[0].cpu;
    assert(cpu->vertex_count && cpu->vertices);
    mesh_vertex_t *output = malloc(cpu->vertex_count * sizeof(*output));
    if (!output)
        return GLTF_ERR_ALLOC;
    morph->base = cpu->vertices;
    gltf_status_t status = gltf_morph_deform(asset, output, cpu->vertex_count, &morph->rest);
    if (status == GLTF_OK) {
        cpu->vertices = output;
    } else {
        morph->base = NULL;
        free(output);
    }
    return status;
}
