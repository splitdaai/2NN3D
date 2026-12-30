/* Compare PNG and compressed uploads through rendered pixels on GL and WebGL. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum {
    GPU_MEMORY_MAX_BYTES = 128,
    GPU_MEMORY_SIDE_PX = 2,
    GPU_MEMORY_KTX_SIDE = 8,
    GPU_MEMORY_SAMPLE_ROWS = 22,
    GPU_MEMORY_CENTER = GPU_WIDTH * (GPU_HEIGHT / 2) + GPU_WIDTH / 2,
    GPU_MEMORY_DISTANCE_M = 3,
    GPU_MEMORY_RED = 0,
    GPU_MEMORY_BLUE = 2
};

/* 4097 by 2 RGB PNG header, then an unfinished IDAT. Decoding it would fail. */
static const uint8_t GPU_MEMORY_OVERSIZED[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x10, 0x01, 0x00, 0x00, 0x00, 0x02,
    0x08, 0x02, 0x00, 0x00, 0x00, 0xb8, 0x15, 0xe5, 0xbb, 0x00, 0x00, 0x00,
    0x00, 0x49, 0x44, 0x41, 0x54
};

/* Check the expected status from borrowed PNG bytes. Return GPU_ERR_PICTURE on mismatch. */
static gpu_status_t gpu_memory_reject(const char *label, const uint8_t *bytes, size_t size,
                                       texture_status_t expected);

/* Check the matching PNG uploads on a borrowed live game. Return GPU_ERR_ASSET on load failure. */
static gpu_status_t gpu_memory_check_png(game_t *game);

/* Compare compressed pixels on supported hardware. Check the fallback on all devices. */
static gpu_status_t gpu_memory_check_ktx(game_t *game);

/* Compare one expected upload with the original RGBA rows, allowing absent BC3 support. */
static gpu_status_t gpu_memory_check_rows(game_t *game, const char *path, bool compressed);

/* Build the lossless red-over-blue reference. The caller owns a successful upload. */
static texture_status_t gpu_memory_rows(texture_t *out);

/* Read the PNG at a borrowed path into caller storage. Return GPU_ERR_FILE on I/O failure. */
static gpu_status_t gpu_memory_read(uint8_t bytes[GPU_MEMORY_MAX_BYTES], size_t *out_size,
                                     const char *path);

/* Compare borrowed textures on one quad. Propagate setup, drawing or comparison failure. */
static gpu_status_t gpu_memory_compare(game_t *game, texture_t file, texture_t memory,
                                       int32_t side);

/* Render the borrowed quad with the given texture. Return GPU_ERR_SCENE or a drawing error. */
static gpu_status_t gpu_memory_draw(game_t *game, gpu_frame_t *out, gpu_quad_t *quad,
                                     texture_t texture);

/* True if the borrowed frames match the fixture's visible red and blue rows. */
static bool gpu_memory_frames_match(const gpu_frame_t *file, const gpu_frame_t *memory);

gpu_status_t gpu_check_texture_memory(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    const uint8_t corrupt[] = {'P', 'N', 'G'};
    gpu_status_t decode = gpu_memory_reject("corrupt PNG", corrupt, sizeof(corrupt),
                                            TEXTURE_ERR_DECODE);
    gpu_status_t limit = gpu_memory_reject("oversized PNG header", GPU_MEMORY_OVERSIZED,
                                           sizeof(GPU_MEMORY_OVERSIZED), TEXTURE_ERR_LIMIT);
    if (decode != GPU_OK || limit != GPU_OK)
        return GPU_ERR_PICTURE;
    gpu_status_t status = gpu_memory_check_png(game);
    return status == GPU_OK ? gpu_memory_check_ktx(game) : status;
}

static gpu_status_t gpu_memory_reject(const char *label, const uint8_t *bytes, size_t size,
                                       texture_status_t expected)
{
    assert(label && bytes && size);
    texture_t texture = texture_empty();
    texture_status_t status = texture_load_2d_memory(&texture, bytes, size, TEXTURE_SRGB);
    bool rejected = status == expected && !texture_is_live(texture) && render_device_is_ok();
    texture_deinit(&texture);
    printf("%s memory %s (%d, expected %d)\n", rejected ? "PASS" : "FAIL", label,
           status, expected);
    return rejected ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_memory_check_png(game_t *game)
{
    assert(game);
    char path[PATH_BYTES] = {0};
    if (gpu_asset_path(path, sizeof(path), "assets/memory.png") != GPU_OK)
        return GPU_ERR_ASSET;
    uint8_t bytes[GPU_MEMORY_MAX_BYTES] = {0};
    size_t size = 0;
    gpu_status_t result = gpu_memory_read(bytes, &size, path);
    if (result != GPU_OK)
        return result;
    texture_t file = texture_empty();
    texture_t memory = texture_empty();
    texture_status_t file_status = texture_load_2d(&file, path, TEXTURE_SRGB);
    texture_status_t memory_status = texture_load_2d_memory(&memory, bytes, size, TEXTURE_SRGB);
    result = GPU_ERR_ASSET;
    if (file_status == TEXTURE_OK && memory_status == TEXTURE_OK)
        result = gpu_memory_compare(game, file, memory, GPU_MEMORY_SIDE_PX);
    uint32_t old_name = memory.id;
    texture_deinit(&memory);
    texture_deinit(&file);
    bool released = !texture_is_live(memory) && !render_device_count_objects(old_name, 0, 0);
    if (!released || !render_device_is_ok())
        result = GPU_ERR_RENDER;
    printf("%s memory PNG matches rendered file PNG and releases its texture (%d)\n",
           result == GPU_OK ? "PASS" : "FAIL", result);
    return result;
}

static gpu_status_t gpu_memory_check_ktx(game_t *game)
{
    assert(game);
    char path[PATH_BYTES] = {0};
    char fallback[PATH_BYTES] = {0};
    if (gpu_asset_path(path, sizeof(path), "assets/rows.ktx2") != GPU_OK ||
        gpu_asset_path(fallback, sizeof(fallback), "assets/memory.png") != GPU_OK)
        return GPU_ERR_ASSET;
    texture_t texture = texture_empty();
    texture_status_t loaded = texture_load_ktx2(&texture, path, fallback, TEXTURE_LINEAR);
    bool original = loaded == TEXTURE_OK && texture.width_px == GPU_MEMORY_SIDE_PX;
    texture_deinit(&texture);
    if (!original || !render_device_is_ok())
        return GPU_ERR_ASSET;

    char plain[PATH_BYTES] = {0};
    if (gpu_asset_path(plain, sizeof(plain), "assets/plain.ktx2") != GPU_OK)
        return GPU_ERR_ASSET;
    gpu_status_t result = gpu_memory_check_rows(game, plain, false);
    return result == GPU_OK ? gpu_memory_check_rows(game, path, true) : result;
}

static gpu_status_t gpu_memory_check_rows(game_t *game, const char *path, bool compressed)
{
    assert(game && path);
    texture_t texture = texture_empty();
    texture_status_t loaded = texture_load_ktx2(&texture, path, NULL, TEXTURE_SRGB);
    if (compressed && loaded == TEXTURE_ERR_UNSUPPORTED) {
        printf("PASS KTX2 fallback, skipping unsupported BC3 sRGB pixels\n");
        return !texture_is_live(texture) && render_device_is_ok() ? GPU_OK : GPU_ERR_RENDER;
    }
    texture_t reference = texture_empty();
    gpu_status_t result = GPU_ERR_ASSET;
    if (loaded == TEXTURE_OK && gpu_memory_rows(&reference) == TEXTURE_OK)
        result = gpu_memory_compare(game, reference, texture, GPU_MEMORY_KTX_SIDE);
    texture_deinit(&reference);
    texture_deinit(&texture);
    printf("%s KTX2 %s rows match RGBA reference (%d)\n",
           result == GPU_OK ? "PASS" : "FAIL", compressed ? "BC3" : "zlib", result);
    return render_device_is_ok() ? result : GPU_ERR_RENDER;
}

static texture_status_t gpu_memory_rows(texture_t *out)
{
    assert(out);
    enum { PIXELS = GPU_MEMORY_KTX_SIDE * GPU_MEMORY_KTX_SIDE, HALF = PIXELS / 2 };
    uint8_t pixels[PIXELS][TEXTURE_CHANNELS] = {0};
    for (size_t i = 0; i < PIXELS; i++) {
        pixels[i][i < HALF ? GPU_MEMORY_BLUE : GPU_MEMORY_RED] = UINT8_MAX;
        pixels[i][TEXTURE_CHANNELS - 1] = UINT8_MAX;
    }
    texture_rgba8_t image = {
        .pixels = pixels[0], .bytes = sizeof(pixels),
        .height_px = GPU_MEMORY_KTX_SIDE, .width_px = GPU_MEMORY_KTX_SIDE
    };
    return texture_upload_rgba(out, image, TEXTURE_SRGB);
}

static gpu_status_t gpu_memory_read(uint8_t bytes[GPU_MEMORY_MAX_BYTES], size_t *out_size,
                                     const char *path)
{
    assert(path && bytes && out_size);
    *out_size = 0;
    FILE *file = fopen(path, "rb");
    if (!file)
        return GPU_ERR_FILE;
    size_t size = fread(bytes, 1, GPU_MEMORY_MAX_BYTES, file);
    bool complete = feof(file) && !ferror(file);
    int closed = fclose(file);
    if (!complete || closed != 0 || size == 0)
        return GPU_ERR_FILE;
    *out_size = size;
    return GPU_OK;
}

static gpu_status_t gpu_memory_compare(game_t *game, texture_t file, texture_t memory,
                                       int32_t side)
{
    assert(game);
    if (file.width_px != side || file.height_px != side ||
        memory.width_px != file.width_px || memory.height_px != file.height_px)
        return GPU_ERR_ASSET;
    gpu_quad_t *quad = calloc(1, sizeof(*quad));
    if (!quad)
        return GPU_ERR_ALLOC;
    const vec3_t shape = {.x = 1, .y = 1, .z = -GPU_MEMORY_DISTANCE_M};
    gpu_status_t status = gpu_quad_init(quad, game, shape);
    if (status == GPU_OK)
        status = gpu_memory_draw(game, &game->baseline, quad, file);
    if (status == GPU_OK)
        status = gpu_memory_draw(game, &game->candidate, quad, memory);
    mesh_deinit(&quad->mesh);
    free(quad);
    if (status != GPU_OK)
        return status;
    bool same = gpu_memory_frames_match(&game->baseline, &game->candidate);
    return same ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_memory_draw(game_t *game, gpu_frame_t *out, gpu_quad_t *quad,
                                     texture_t texture)
{
    assert(game && quad && out);
    if (scene_set_drawable(&quad->scene, quad->surface, quad->mesh, texture) != SCENE_OK)
        return GPU_ERR_SCENE;
    const render_pass_t pass = {
        .scene = &quad->scene, .camera = &quad->camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {.z = -1}, .ambient = 1, .exposure = 1,
                .tone = RENDER_TONE_NONE}
    };
    return gpu_read_pass(&game->renderer, out, &pass);
}

static bool gpu_memory_frames_match(const gpu_frame_t *file, const gpu_frame_t *memory)
{
    assert(file && memory);
    size_t delta = GPU_MEMORY_SAMPLE_ROWS * GPU_WIDTH;
    const uint8_t *top = file->pixels[GPU_MEMORY_CENTER + delta];
    const uint8_t *bottom = file->pixels[GPU_MEMORY_CENTER - delta];
    bool visible = top[GPU_MEMORY_RED] > top[GPU_MEMORY_BLUE] &&
                   bottom[GPU_MEMORY_BLUE] > bottom[GPU_MEMORY_RED];
    return visible && memcmp(file, memory, sizeof(*file)) == 0;
}
