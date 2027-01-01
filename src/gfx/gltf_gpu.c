/* Owns uploaded glTF meshes and textures, shared by every placement. */

#include <assert.h>
#include <stdlib.h>

#include "../core/gltf_gpu_internal.h"
#include "gl.h"
#include "nn3d/gltf_gpu.h"
#include "nn3d/mesh_gpu.h"

static const uint8_t GLTF_WHITE[TEXTURE_CHANNELS] = {255, 255, 255, 255};

/* Reserve a sparse image cache and upload only maps used by a primitive. */
static gltf_status_t gltf_upload_images(gltf_gpu_t *gpu);

/* Resolve the borrowed primitive's maps into the shared cache. Propagate upload failure. */
static gltf_status_t gltf_upload_material(gltf_gpu_t *gpu, const gltf_mesh_t *mesh);

/* Upload a referenced image once per encoding. NN_NONE leaves the cache untouched. */
static gltf_status_t gltf_upload_map(gltf_gpu_t *gpu, gltf_map_t map);

/* Uploads each primitive once, sharing a white texel for factor-only materials. */
static gltf_status_t gltf_upload_meshes(gltf_gpu_t *gpu);

gltf_status_t gltf_gpu_create(gltf_gpu_t **out, const gltf_asset_t *asset)
{
    if (!out)
        return GLTF_ERR_ARG;
    *out = NULL;
    if (!asset)
        return GLTF_ERR_ARG;
    gltf_gpu_t *gpu = calloc(1, sizeof(*gpu));
    if (!gpu)
        return GLTF_ERR_ALLOC;
    gpu->asset = asset;
    gltf_status_t status = gltf_upload_images(gpu);
    if (status == GLTF_OK)
        status = gltf_upload_meshes(gpu);
    if (status != GLTF_OK) {
        gltf_gpu_destroy(gpu);
        return status;
    }
    *out = gpu;
    return GLTF_OK;
}

gltf_status_t gltf_gpu_morph(gltf_gpu_t *gpu, mesh_t *out, const gltf_morph_pose_t *pose)
{
    if (!gpu || !out || !pose || !gltf_asset_info(gpu->asset).morph_targets)
        return GLTF_ERR_ARG;
    const gltf_mesh_t *part = gltf_asset_mesh(gpu->asset, 0);
    assert(part && gpu->meshes);
    mesh_cpu_t cpu = part->cpu;
    size_t bytes = cpu.vertex_count * sizeof(*cpu.vertices);
    if (!gpu->posed)
        gpu->posed = malloc(bytes);
    if (!gpu->posed)
        return GLTF_ERR_ALLOC;
    cpu.vertices = gpu->posed;
    gltf_status_t status = gltf_morph_deform(gpu->asset, cpu.vertices, cpu.vertex_count, pose);
    if (status != GLTF_OK)
        return status;
    mesh_t *mesh = &gpu->meshes[0];
    glBindBuffer(GL_ARRAY_BUFFER, mesh->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, cpu.vertices, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    if (glGetError() != GL_NO_ERROR)
        return GLTF_ERR_UPLOAD;
    mesh->radius_m = mesh_radius(&cpu);
    ++mesh->vertex_revision;
    *out = *mesh;
    return GLTF_OK;
}

void gltf_gpu_destroy(gltf_gpu_t *gpu)
{
    if (!gpu)
        return;
    gltf_info_t info = gltf_asset_info(gpu->asset);
    if (gpu->meshes) {
        for (size_t i = 0; i < info.meshes; i++)
            mesh_deinit(&gpu->meshes[i]);
    }
    if (gpu->images) {
        for (size_t i = 0; i < info.images; i++) {
            for (size_t space = 0; space < TEXTURE_SPACE_COUNT; space++)
                texture_deinit(&gpu->images[i].by_space[space]);
        }
    }
    texture_deinit(&gpu->white);
    free(gpu->posed);
    free(gpu->meshes);
    free(gpu->images);
    free(gpu);
}

static gltf_status_t gltf_upload_images(gltf_gpu_t *gpu)
{
    assert(gpu && gpu->asset);
    gltf_info_t info = gltf_asset_info(gpu->asset);
    if (!info.images)
        return GLTF_OK;
    gpu->images = calloc(info.images, sizeof(*gpu->images));
    if (!gpu->images)
        return GLTF_ERR_ALLOC;
    for (size_t i = 0; i < info.meshes; i++) {
        const gltf_mesh_t *mesh = gltf_asset_mesh(gpu->asset, i);
        gltf_status_t status = gltf_upload_material(gpu, mesh);
        if (status != GLTF_OK)
            return status;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_upload_material(gltf_gpu_t *gpu, const gltf_mesh_t *mesh)
{
    assert(gpu && mesh);
    for (size_t i = 0; i < GLTF_MAP_COUNT; i++) {
        gltf_status_t status = gltf_upload_map(gpu, mesh->maps[i]);
        if (status != GLTF_OK)
            return status;
    }
    return GLTF_OK;
}

static gltf_status_t gltf_upload_map(gltf_gpu_t *gpu, gltf_map_t map)
{
    assert(gpu && gpu->images && map.space < TEXTURE_SPACE_COUNT);
    if (nn_is_none(map.image))
        return GLTF_OK;
    assert(map.image < gltf_asset_info(gpu->asset).images);
    texture_t *target = &gpu->images[map.image].by_space[map.space];
    if (texture_is_live(*target))
        return GLTF_OK;
    const gltf_image_t *image = gltf_asset_image(gpu->asset, map.image);
    texture_rgba8_t pixels = {
        .pixels = image->pixels,
        .bytes = (size_t)image->width_px * (size_t)image->height_px * TEXTURE_CHANNELS,
        .width_px = image->width_px,
        .height_px = image->height_px
    };
    texture_status_t status = texture_upload_rgba(target, pixels, map.space);
    return status == TEXTURE_OK ? GLTF_OK : GLTF_ERR_UPLOAD;
}

static gltf_status_t gltf_upload_meshes(gltf_gpu_t *gpu)
{
    assert(gpu && gpu->asset);
    size_t count = gltf_asset_info(gpu->asset).meshes;
    size_t joints = gltf_asset_skeleton(gpu->asset).count;
    if (!count)
        return GLTF_OK;
    gpu->meshes = calloc(count, sizeof(*gpu->meshes));
    if (!gpu->meshes)
        return GLTF_ERR_ALLOC;
    bool needs_white = false;
    for (size_t i = 0; i < count; i++) {
        const gltf_mesh_t *part = gltf_asset_mesh(gpu->asset, i);
        mesh_t *mesh = &gpu->meshes[i];
        mesh_status_t status = MESH_OK;
        if (part->weights)
            status = mesh_upload_skin(mesh, &part->cpu, part->weights, joints);
        else
            status = mesh_upload(mesh, &part->cpu);
        if (status != MESH_OK)
            return GLTF_ERR_UPLOAD;
        needs_white |= nn_is_none(part->maps[GLTF_MAP_BASE_COLOR].image);
    }
    if (!needs_white)
        return GLTF_OK;
    texture_rgba8_t pixel = {
        .pixels = GLTF_WHITE, .bytes = sizeof(GLTF_WHITE), .width_px = 1, .height_px = 1
    };
    texture_status_t status = texture_upload_rgba(&gpu->white, pixel, TEXTURE_SRGB);
    return status == TEXTURE_OK ? GLTF_OK : GLTF_ERR_UPLOAD;
}
