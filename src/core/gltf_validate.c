/* Check sizes by subtraction before loading binary buffers or dereferencing a view. */

#include <string.h>

#include "gltf_import.h"

/* Only two extension names are supported, and glTF requires distinct entries. */
enum { GLTF_MAX_REQUIRED_EXTENSIONS = 2 };

/* Checks the document version, supported features and table limits. */
static gltf_status_t gltf_check_header(const cgltf_data *data);

/* Rejects unsupported geometry before cgltf validates accessors for that geometry. */
static gltf_status_t gltf_check_mesh(const cgltf_mesh *mesh);

/* Checks a byte range against the buffer's declared size. */
static gltf_status_t gltf_check_view(const cgltf_buffer_view *view);

/* Proves every element fits, including the final one in a strided view. */
static gltf_status_t gltf_check_accessor(const cgltf_accessor *accessor);

/* Checks the resource formats supported by the material renderer. */
static gltf_status_t gltf_check_textures(const cgltf_data *data);

gltf_status_t gltf_validate(cgltf_data *data)
{
    GLTF_TRY(gltf_check_header(data));
    for (size_t i = 0; i < data->buffers_count; i++) {
        if (!data->buffers[i].size || data->buffers[i].size > GLTF_MAX_BYTES)
            return GLTF_ERR_LIMIT;
    }
    GLTF_TRY(gltf_check_textures(data));
    for (size_t i = 0; i < data->meshes_count; i++)
        GLTF_TRY(gltf_check_mesh(&data->meshes[i]));
    for (size_t i = 0; i < data->buffer_views_count; i++)
        GLTF_TRY(gltf_check_view(&data->buffer_views[i]));
    for (size_t i = 0; i < data->accessors_count; i++)
        GLTF_TRY(gltf_check_accessor(&data->accessors[i]));
    cgltf_result result = cgltf_validate(data);
    return result == cgltf_result_success ? GLTF_OK : GLTF_ERR_FORMAT;
}

static gltf_status_t gltf_check_header(const cgltf_data *data)
{
    if (!data || !data->asset.version || strcmp(data->asset.version, "2.0") != 0)
        return GLTF_ERR_FORMAT;
    if (data->extensions_required_count > GLTF_MAX_REQUIRED_EXTENSIONS)
        return GLTF_ERR_UNSUPPORTED;
    for (size_t i = 0; i < data->extensions_required_count; i++) {
        const char *name = data->extensions_required[i];
        if (!name || (strcmp(name, GLTF_CLEARCOAT) && strcmp(name, GLTF_TRANSMISSION)))
            return GLTF_ERR_UNSUPPORTED;
    }
    if (data->skins_count > 1 ||
        (data->skins_count && data->meshes_count != 1))
        return GLTF_ERR_UNSUPPORTED;
    if (data->nodes_count > GLTF_MAX_ITEMS || data->meshes_count > GLTF_MAX_ITEMS ||
        data->images_count > GLTF_MAX_ITEMS || data->animations_count > GLTF_MAX_ITEMS ||
        (data->skins_count && data->skins[0].joints_count > GLTF_MAX_ITEMS))
        return GLTF_ERR_LIMIT;
    return GLTF_OK;
}

static gltf_status_t gltf_check_mesh(const cgltf_mesh *mesh)
{
    if (!mesh->primitives_count)
        return GLTF_ERR_FORMAT;
    for (size_t i = 0; i < mesh->primitives_count; i++) {
        const cgltf_primitive *part = &mesh->primitives[i];
        if (part->targets_count > GLTF_MORPH_TARGETS)
            return GLTF_ERR_LIMIT;
        if (part->type != cgltf_primitive_type_triangles || part->has_draco_mesh_compression)
            return GLTF_ERR_UNSUPPORTED;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_check_view(const cgltf_buffer_view *view)
{
    if (view->has_meshopt_compression)
        return GLTF_ERR_UNSUPPORTED;
    size_t bytes = view->buffer->size;
    if (!view->size || view->offset > bytes || view->size > bytes - view->offset)
        return GLTF_ERR_FORMAT;
    return GLTF_OK;
}

static gltf_status_t gltf_check_accessor(const cgltf_accessor *accessor)
{
    if (accessor->is_sparse)
        return GLTF_ERR_UNSUPPORTED;
    const cgltf_buffer_view *view = accessor->buffer_view;
    if (!view || !accessor->count || accessor->offset > view->size)
        return GLTF_ERR_FORMAT;
    size_t unit = cgltf_component_size(accessor->component_type);
    size_t width = cgltf_calc_size(accessor->type, accessor->component_type);
    size_t stride = accessor->stride;
    size_t available = view->size - accessor->offset;
    if (!unit || !width || width > available || stride < width || stride % unit)
        return GLTF_ERR_FORMAT;
    if ((view->offset + accessor->offset) % unit)
        return GLTF_ERR_FORMAT;
    if (accessor->count - 1 > (available - width) / stride)
        return GLTF_ERR_FORMAT;
    return GLTF_OK;
}

static gltf_status_t gltf_check_textures(const cgltf_data *data)
{
    for (size_t i = 0; i < data->textures_count; i++) {
        const cgltf_texture *texture = &data->textures[i];
        if (texture->has_basisu || texture->has_webp)
            return GLTF_ERR_UNSUPPORTED;
        if (!texture->image)
            return GLTF_ERR_FORMAT;
    }
    for (size_t i = 0; i < data->images_count; i++) {
        const cgltf_image *image = &data->images[i];
        if (image->mime_type && strcmp(image->mime_type, "image/png") != 0 &&
            strcmp(image->mime_type, "image/jpeg") != 0)
            return GLTF_ERR_UNSUPPORTED;
        if (image->uri && strstr(image->uri, ".ktx2"))
            return GLTF_ERR_UNSUPPORTED;
    }
    return GLTF_OK;
}
