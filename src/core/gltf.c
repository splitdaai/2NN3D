/* Owns the translation from a temporary cgltf document to engine storage. */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "gltf_import.h"
#include "stb_image.h"

/* Deviation: cgltf's allocator callbacks take an untyped context. Charge all parser
 * allocations, including temporary tokens, to one budget for the duration of a load. */
static void *gltf_allocate(void *context, cgltf_size size);

/* Releases one cgltf allocation. The budget counts cumulative work. */
static void gltf_release(void *context, void *memory);

static const cgltf_memory_options GLTF_MEMORY = {
    .alloc_func = gltf_allocate, .free_func = gltf_release
};

/* Publishes an asset only once the temporary document has been translated in full. */
static gltf_status_t gltf_load(gltf_asset_t **out, gltf_source_t source);

/* Parses a document within the remaining memory budget. */
static gltf_status_t gltf_parse(cgltf_data **out, gltf_source_t source, size_t *remaining);

/* Maps a cgltf parser result to the corresponding loader status. */
static gltf_status_t gltf_translate_parse_result(cgltf_result result);

/* Fills a zeroed asset. The caller destroys partial results on failure. */
static gltf_status_t gltf_import(gltf_asset_t *asset, cgltf_data *data, const char *path);

/* Makes an aligned copy only when the first buffer borrows unaligned GLB bytes. */
static gltf_status_t gltf_align_bin(cgltf_data *data);

gltf_status_t gltf_asset_create(gltf_asset_t **out, const char *path)
{
    return gltf_load(out, (gltf_source_t){ .path = path });
}

gltf_status_t gltf_asset_create_memory(gltf_asset_t **out, const uint8_t *bytes, size_t size)
{
    return gltf_load(out, (gltf_source_t){ .bytes = bytes, .size = size });
}

gltf_info_t gltf_asset_info(const gltf_asset_t *asset)
{
    return asset ? asset->info : (gltf_info_t){0};
}

const gltf_mesh_t *gltf_asset_mesh(const gltf_asset_t *asset, size_t index)
{
    if (!asset || index >= asset->info.meshes)
        return NULL;
    return &asset->meshes[index];
}

const gltf_image_t *gltf_asset_image(const gltf_asset_t *asset, size_t index)
{
    if (!asset || index >= asset->info.images)
        return NULL;
    return &asset->images[index];
}

anim_skeleton_t gltf_asset_skeleton(const gltf_asset_t *asset)
{
    return asset ? asset->skeleton : (anim_skeleton_t){0};
}

const anim_clip_t *gltf_asset_clip(const gltf_asset_t *asset, size_t index)
{
    if (!asset || index >= asset->info.clips)
        return NULL;
    return &asset->animations[index].clip;
}

void gltf_asset_destroy(gltf_asset_t *asset)
{
    if (!asset)
        return;
    for (size_t i = 0; i < asset->info.meshes; i++) {
        mesh_cpu_deinit(&asset->meshes[i].cpu);
        free(asset->meshes[i].weights);
    }
    for (size_t i = 0; i < asset->info.images; i++)
        stbi_image_free(asset->images[i].pixels);
    for (size_t i = 0; i < asset->info.clips; ++i) {
        free(asset->animations[i].channels);
        free(asset->animations[i].keys);
        free(asset->animations[i].times_s);
    }
    gltf_free_morph(asset);
    free(asset->animations);
    free(asset->joints);
    free(asset->images);
    free(asset->meshes);
    free(asset->nodes);
    free(asset);
}

gltf_status_t gltf_charge_bytes(size_t *remaining, size_t count, size_t stride)
{
    assert(remaining && stride);
    if (count > *remaining / stride)
        return GLTF_ERR_LIMIT;
    *remaining -= count * stride;
    return GLTF_OK;
}

static void *gltf_allocate(void *context, cgltf_size size)
{
    assert(context != NULL);
    gltf_status_t status = gltf_charge_bytes(context, size, 1);
    if (status != GLTF_OK)
        return NULL;
    return malloc(size ? size : 1);
}

static void gltf_release(void *context, void *memory)
{
    (void)context;
    free(memory);
}

static gltf_status_t gltf_load(gltf_asset_t **out, gltf_source_t source)
{
    if (!out)
        return GLTF_ERR_ARG;
    *out = NULL;
    if (!source.path && !source.bytes)
        return GLTF_ERR_ARG;
    if (source.size > GLTF_MAX_BYTES)
        return GLTF_ERR_LIMIT;
    size_t remaining = GLTF_MAX_BYTES;
    cgltf_data *data = NULL;
    gltf_status_t status = gltf_parse(&data, source, &remaining);
    if (status != GLTF_OK)
        return status;
    gltf_asset_t *asset = calloc(1, sizeof(*asset));
    if (asset)
        status = gltf_import(asset, data, source.path);
    else
        status = GLTF_ERR_ALLOC;
    cgltf_free(data);
    if (status == GLTF_OK)
        *out = asset;
    else
        gltf_asset_destroy(asset);
    return status;
}

static gltf_status_t gltf_parse(cgltf_data **out, gltf_source_t source, size_t *remaining)
{
    assert(out && remaining);
    cgltf_options options = { .memory = GLTF_MEMORY };
    options.memory.user_data = remaining;
    if (source.path) {
        cgltf_result result = cgltf_parse_file(&options, source.path, out);
        return gltf_translate_parse_result(result);
    }
    cgltf_result result = cgltf_parse(&options, source.bytes, source.size, out);
    return gltf_translate_parse_result(result);
}

static gltf_status_t gltf_translate_parse_result(cgltf_result result)
{
    if (result == cgltf_result_file_not_found || result == cgltf_result_io_error)
        return GLTF_ERR_FILE;
    if (result == cgltf_result_out_of_memory)
        return GLTF_ERR_ALLOC;
    return result == cgltf_result_success ? GLTF_OK : GLTF_ERR_FORMAT;
}

static gltf_status_t gltf_import(gltf_asset_t *asset, cgltf_data *data, const char *path)
{
    assert(asset && data);
    gltf_status_t status = gltf_validate(data);
    if (status != GLTF_OK)
        return status;
    cgltf_options options = { .memory = data->memory };
    cgltf_result result = cgltf_load_buffers(&options, data, path);
    if (result == cgltf_result_out_of_memory)
        return GLTF_ERR_ALLOC;
    if (result != cgltf_result_success)
        return GLTF_ERR_FILE;
    for (size_t i = 0; i < data->buffers_count; i++) {
        if (!data->buffers[i].data)
            return GLTF_ERR_FILE;
    }
    status = gltf_align_bin(data);
    if (status != GLTF_OK)
        return status;
    asset->info.materials = data->materials_count;
    status = gltf_read_nodes(asset, data);
    if (status != GLTF_OK)
        return status;
    status = gltf_read_meshes(asset, data, GLTF_MAX_BYTES);
    if (status != GLTF_OK)
        return status;
    if (data->skins_count) {
        status = gltf_read_skin(asset, data, GLTF_MAX_BYTES);
        if (status != GLTF_OK)
            return status;
    }
    return gltf_read_images(asset, data, path, GLTF_MAX_BYTES);
}

static gltf_status_t gltf_align_bin(cgltf_data *data)
{
    assert(data);
    if (!data->buffers_count || !data->bin || (uintptr_t)data->bin % _Alignof(float) == 0)
        return GLTF_OK;
    cgltf_buffer *buffer = &data->buffers[0];
    if (buffer->data != data->bin)
        return GLTF_OK;
    /* cgltf_load_buffers checked the declared byte count against the BIN chunk.
     * Transfer the copy to the document so cgltf_free releases it on every exit. */
    void *copy = gltf_allocate(data->memory.user_data, buffer->size);
    if (!copy)
        return GLTF_ERR_ALLOC;
    memcpy(copy, buffer->data, buffer->size);
    buffer->data = copy;
    buffer->data_free_method = cgltf_data_free_method_memory_free;
    return GLTF_OK;
}
