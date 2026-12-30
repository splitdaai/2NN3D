/* Decode one indexed CPU mesh per triangle primitive. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gltf_import.h"
#include "scene_material.h"

enum { GLTF_UV = 2, GLTF_BLUE = 2 };

/* glTF defaults to a fully rough white metal when a primitive omits its material. */
static const cgltf_material GLTF_DEFAULT_MATERIAL = {
    .pbr_metallic_roughness = {
        .base_color_factor = {1, 1, 1, 1}, .metallic_factor = 1, .roughness_factor = 1
    }
};

typedef struct {
    const cgltf_texture_view *view;
    texture_space_t space;
} gltf_map_source_t;

typedef struct {
    const cgltf_accessor *position;
    const cgltf_accessor *normal;
    const cgltf_accessor *uv;
    const cgltf_accessor *tangent;
    const cgltf_accessor *indices;
    bool skinned;
} gltf_channels_t;

/* Allocates the primitive table, capping repeated references to shared buffers. */
static gltf_status_t gltf_allocate_meshes(gltf_asset_t *asset, const cgltf_data *data);

/* Writes one source mesh's primitives into its contiguous range in the asset. */
static gltf_status_t gltf_read_primitives(gltf_mesh_t *out, size_t *remaining,
                                          const cgltf_mesh *mesh, const cgltf_data *data);

/* Converts one triangle primitive within the remaining output budget. */
static gltf_status_t gltf_read_primitive(gltf_mesh_t *out, size_t *remaining,
                                         const cgltf_primitive *part, const cgltf_data *data);

/* Resolve the borrowed opaque material or the glTF default for an absent material. */
static gltf_status_t gltf_read_material(gltf_mesh_t *out, const cgltf_material *material,
                                        const cgltf_data *data, bool has_uv);

/* Apply scalar layers to the borrowed output. Required texture layers are unsupported. */
static gltf_status_t gltf_read_finish(scene_material_t *out, const cgltf_material *material,
                                      const cgltf_data *data);

/* Validate the borrowed material factors before conversion. */
static bool gltf_is_material_valid(const cgltf_material *material);

/* Require each component of a borrowed glTF factor to be finite in [0, 1]. */
static bool gltf_is_factor_valid(const float *values, size_t count);

/* Fill borrowed map slots. Reject missing UVs, transformed maps or extra UV sets. */
static gltf_status_t gltf_read_maps(gltf_mesh_t *out, const cgltf_material *material,
                                    const cgltf_data *data, bool has_uv);

/* Verifies each requested vertex attribute's shape before decoding. */
static gltf_status_t gltf_check_channels(const gltf_channels_t *channels);

/* Reserves a vertex per corner if flat normals must be computed. */
static gltf_status_t gltf_reserve_geometry(gltf_mesh_t *out, size_t *remaining,
                                           const gltf_channels_t *channels);

/* Imports indices and attributes. An absent index accessor means consecutive vertices. */
static gltf_status_t gltf_read_geometry(gltf_mesh_t *out, const gltf_channels_t *channels);

/* Decodes a single vertex from the source accessors. */
static gltf_status_t gltf_read_vertex(gltf_mesh_t *out, size_t index,
                                      const gltf_channels_t *channels, size_t source);

/* Requires finite values even when the binary layout is valid. */
static gltf_status_t gltf_read_values(float *out, size_t count, const cgltf_accessor *accessor,
                                      size_t source);

gltf_status_t gltf_read_meshes(gltf_asset_t *asset, const cgltf_data *data, size_t remaining)
{
    assert(asset && data);
    gltf_status_t status = gltf_allocate_meshes(asset, data);
    if (status != GLTF_OK)
        return status;
    size_t index = 0;
    for (size_t i = 0; i < data->meshes_count; i++) {
        const cgltf_mesh *mesh = &data->meshes[i];
        status = gltf_read_primitives(&asset->meshes[index], &remaining, mesh, data);
        if (status != GLTF_OK)
            return status;
        index += mesh->primitives_count;
    }
    return gltf_read_morph(asset, data, remaining);
}

static gltf_status_t gltf_allocate_meshes(gltf_asset_t *asset, const cgltf_data *data)
{
    assert(asset && data);
    size_t count = 0;
    for (size_t i = 0; i < data->meshes_count; i++)
        count += data->meshes[i].primitives_count;
    if (count > GLTF_MAX_ITEMS)
        return GLTF_ERR_LIMIT;
    if (!count)
        return GLTF_OK;
    asset->meshes = calloc(count, sizeof(*asset->meshes));
    if (!asset->meshes)
        return GLTF_ERR_ALLOC;
    asset->info.meshes = count;
    return GLTF_OK;
}

static gltf_status_t gltf_read_primitives(gltf_mesh_t *out, size_t *remaining,
                                          const cgltf_mesh *mesh, const cgltf_data *data)
{
    assert(out && remaining && mesh && data);
    for (size_t i = 0; i < mesh->primitives_count; i++) {
        gltf_status_t status = gltf_read_primitive(&out[i], remaining, &mesh->primitives[i], data);
        if (status != GLTF_OK)
            return status;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_read_primitive(gltf_mesh_t *out, size_t *remaining,
                                         const cgltf_primitive *part, const cgltf_data *data)
{
    assert(out && remaining && part && data);
    const gltf_channels_t channels = {
        .skinned = data->skins_count != 0,
        .position = cgltf_find_accessor(part, cgltf_attribute_type_position, 0),
        .normal = cgltf_find_accessor(part, cgltf_attribute_type_normal, 0),
        .uv = cgltf_find_accessor(part, cgltf_attribute_type_texcoord, 0),
        .tangent = cgltf_find_accessor(part, cgltf_attribute_type_tangent, 0),
        .indices = part->indices
    };
    gltf_status_t status = gltf_read_material(out, part->material, data, channels.uv != NULL);
    if (status != GLTF_OK)
        return status;
    status = gltf_check_channels(&channels);
    if (status != GLTF_OK)
        return status;
    status = gltf_reserve_geometry(out, remaining, &channels);
    if (status != GLTF_OK)
        return status;
    status = gltf_read_geometry(out, &channels);
    if (status != GLTF_OK)
        return status;
    return gltf_complete_frame(out, !channels.normal, !channels.tangent);
}

static gltf_status_t gltf_read_material(gltf_mesh_t *out, const cgltf_material *material,
                                        const cgltf_data *data, bool has_uv)
{
    assert(out && data);
    if (!material)
        material = &GLTF_DEFAULT_MATERIAL;
    if (material->alpha_mode != cgltf_alpha_mode_opaque)
        return GLTF_ERR_UNSUPPORTED;
    if (!gltf_is_material_valid(material))
        return GLTF_ERR_FORMAT;
    const cgltf_pbr_metallic_roughness *base = &material->pbr_metallic_roughness;
    const float *color = base->base_color_factor;
    const float *emission = material->emissive_factor;
    out->material = scene_material_default();
    out->material.tint = vec_make(color[0], color[1], color[GLTF_BLUE]);
    out->material.metallic = base->metallic_factor;
    out->material.roughness = base->roughness_factor;
    GLTF_TRY(gltf_read_finish(&out->material, material, data));
    out->material.emissive = vec_make(emission[0], emission[1], emission[GLTF_BLUE]);
    out->material.emissive_strength = 1;
    if (material->normal_texture.texture)
        out->material.normal_scale = material->normal_texture.scale;
    const cgltf_texture_view *occlusion = &material->occlusion_texture;
    if (occlusion->texture && occlusion->texture == base->metallic_roughness_texture.texture &&
        occlusion->texcoord == 0 && !occlusion->has_transform)
        out->material.occlusion_strength = occlusion->scale;
    return gltf_read_maps(out, material, data, has_uv);
}

static gltf_status_t gltf_read_finish(scene_material_t *out, const cgltf_material *material,
                                      const cgltf_data *data)
{
    assert(out && material && data);
    const cgltf_clearcoat *coat = &material->clearcoat;
    const cgltf_transmission *glass = &material->transmission;
    bool has_coat_map = coat->clearcoat_texture.texture ||
                        coat->clearcoat_roughness_texture.texture ||
                        coat->clearcoat_normal_texture.texture;
    bool has_glass_map = glass->transmission_texture.texture != NULL;
    /* Leave optional mapped layers off to preserve the authored base material. */
    for (size_t i = 0; i < data->extensions_required_count; i++) {
        const char *name = data->extensions_required[i];
        assert(name);
        if ((has_coat_map && strcmp(name, GLTF_CLEARCOAT) == 0) ||
            (has_glass_map && strcmp(name, GLTF_TRANSMISSION) == 0))
            return GLTF_ERR_UNSUPPORTED;
    }
    if (!has_coat_map) {
        out->clearcoat = coat->clearcoat_factor;
        out->clearcoat_roughness = coat->clearcoat_roughness_factor;
    }
    if (!has_glass_map) {
        out->transmission = glass->transmission_factor;
    }
    return GLTF_OK;
}

static bool gltf_is_material_valid(const cgltf_material *material)
{
    assert(material);
    const cgltf_pbr_metallic_roughness *base = &material->pbr_metallic_roughness;
    return (!material->occlusion_texture.texture ||
            scene_is_unit_factor(material->occlusion_texture.scale)) &&
           gltf_is_factor_valid(base->base_color_factor, GLTF_XYZW) &&
           gltf_is_factor_valid(material->emissive_factor, GLTF_XYZ) &&
           scene_is_unit_factor(material->clearcoat.clearcoat_factor) &&
           scene_is_unit_factor(material->clearcoat.clearcoat_roughness_factor) &&
           scene_is_unit_factor(material->transmission.transmission_factor) &&
           scene_is_unit_factor(base->metallic_factor) &&
           scene_is_unit_factor(base->roughness_factor) && isfinite(material->normal_texture.scale);
}

static bool gltf_is_factor_valid(const float *values, size_t count)
{
    assert(values && count <= GLTF_XYZW);
    for (size_t i = 0; i < count; i++) {
        if (!scene_is_unit_factor(values[i]))
            return false;
    }
    return true;
}

static gltf_status_t gltf_read_maps(gltf_mesh_t *out, const cgltf_material *material,
                                    const cgltf_data *data, bool has_uv)
{
    assert(out && material && data);
    const cgltf_pbr_metallic_roughness *base = &material->pbr_metallic_roughness;
    const gltf_map_source_t sources[GLTF_MAP_COUNT] = {
        [GLTF_MAP_BASE_COLOR] = {&base->base_color_texture, TEXTURE_SRGB},
        [GLTF_MAP_METALLIC_ROUGHNESS] = {&base->metallic_roughness_texture, TEXTURE_LINEAR},
        [GLTF_MAP_NORMAL] = {&material->normal_texture, TEXTURE_LINEAR},
        [GLTF_MAP_EMISSIVE] = {&material->emissive_texture, TEXTURE_SRGB}
    };
    for (size_t i = 0; i < GLTF_MAP_COUNT; i++) {
        const cgltf_texture_view *view = sources[i].view;
        if (view->texcoord != 0 || view->has_transform)
            return GLTF_ERR_UNSUPPORTED;
        if (view->texture && !has_uv)
            return GLTF_ERR_FORMAT;
        size_t image = view->texture ? cgltf_image_index(data, view->texture->image) : NN_NONE;
        out->maps[i] = (gltf_map_t){.image = image, .space = sources[i].space};
    }
    return GLTF_OK;
}

static gltf_status_t gltf_check_channels(const gltf_channels_t *channels)
{
    const cgltf_accessor *position = channels->position;
    if (!position || position->type != cgltf_type_vec3 ||
        position->component_type != cgltf_component_type_r_32f)
        return GLTF_ERR_FORMAT;
    if (channels->normal && channels->normal->type != cgltf_type_vec3)
        return GLTF_ERR_FORMAT;
    if (channels->tangent && channels->tangent->type != cgltf_type_vec4)
        return GLTF_ERR_FORMAT;
    if (channels->uv && channels->uv->type != cgltf_type_vec2)
        return GLTF_ERR_FORMAT;
    return GLTF_OK;
}

static gltf_status_t gltf_reserve_geometry(gltf_mesh_t *out, size_t *remaining,
                                           const gltf_channels_t *channels)
{
    assert(out && remaining && channels);
    size_t count = channels->position->count;
    size_t indices = channels->indices ? channels->indices->count : count;
    if (indices % MESH_TRIANGLE_CORNERS)
        return GLTF_ERR_FORMAT;
    out->per_corner = channels->normal == NULL;
    if (out->per_corner)
        count = indices;
    size_t stride = sizeof(mesh_vertex_t);
    if (channels->skinned)
        stride += sizeof(anim_weights_t);
    gltf_status_t status = gltf_charge_bytes(remaining, count, stride);
    if (status != GLTF_OK)
        return status;
    status = gltf_charge_bytes(remaining, indices, sizeof(uint32_t));
    if (status != GLTF_OK)
        return status;
    mesh_cpu_t *cpu = &out->cpu;
    cpu->vertices = calloc(count, sizeof(*cpu->vertices));
    cpu->indices = calloc(indices, sizeof(*cpu->indices));
    if (!cpu->vertices || !cpu->indices)
        return GLTF_ERR_ALLOC;
    cpu->vertex_count = count;
    cpu->index_count = indices;
    return GLTF_OK;
}

static gltf_status_t gltf_read_geometry(gltf_mesh_t *out, const gltf_channels_t *channels)
{
    assert(out && channels);
    const cgltf_accessor *indices = channels->indices;
    for (size_t i = 0; i < out->cpu.index_count; i++) {
        size_t source = indices ? cgltf_accessor_read_index(indices, i) : i;
        if (source >= channels->position->count)
            return GLTF_ERR_FORMAT;
        out->cpu.indices[i] = (uint32_t)(out->per_corner ? i : source);
        if (out->per_corner)
            GLTF_TRY(gltf_read_vertex(out, i, channels, source));
    }
    if (out->per_corner)
        return GLTF_OK;
    for (size_t i = 0; i < out->cpu.vertex_count; i++)
        GLTF_TRY(gltf_read_vertex(out, i, channels, i));
    return GLTF_OK;
}

static gltf_status_t gltf_read_vertex(gltf_mesh_t *out, size_t index,
                                      const gltf_channels_t *channels, size_t source)
{
    assert(out && index < out->cpu.vertex_count);
    float p[GLTF_XYZ] = {0};
    float n[GLTF_XYZ] = {0};
    float uv[GLTF_UV] = {0};
    GLTF_TRY(gltf_read_values(p, GLTF_XYZ, channels->position, source));
    GLTF_TRY(gltf_read_values(n, GLTF_XYZ, channels->normal, source));
    GLTF_TRY(gltf_read_values(uv, GLTF_UV, channels->uv, source));
    out->cpu.vertices[index] = (mesh_vertex_t){
        .px = p[0], .py = p[1], .pz = p[GLTF_Z], .nx = n[0], .ny = n[1], .nz = n[GLTF_Z],
        .u = uv[0], .v = uv[1]
    };
    if (channels->tangent) {
        float t[GLTF_XYZW] = {0};
        GLTF_TRY(gltf_read_values(t, GLTF_XYZW, channels->tangent, source));
        if (fabsf(t[GLTF_W]) != 1)
            return GLTF_ERR_FORMAT;
        out->cpu.vertices[index].tangent = (mesh_tangent_t){
            .x = t[0], .y = t[1], .z = t[GLTF_Z], .w = t[GLTF_W]
        };
    }
    return GLTF_OK;
}

static gltf_status_t gltf_read_values(float *out, size_t count, const cgltf_accessor *accessor,
                                      size_t source)
{
    assert(out && count);
    if (!accessor)
        return GLTF_OK;
    if (source >= accessor->count)
        return GLTF_ERR_FORMAT;
    cgltf_bool read = cgltf_accessor_read_float(accessor, source, out, count);
    if (!read)
        return GLTF_ERR_FORMAT;
    for (size_t i = 0; i < count; i++) {
        if (!isfinite(out[i]))
            return GLTF_ERR_FORMAT;
    }
    return GLTF_OK;
}
