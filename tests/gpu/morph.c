/* morph.c checks live vertex updates on one upload without altering the reference image. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/gltf_gpu.h"

enum { MORPH_BRIGHT = 64, MORPH_MIN_RATIO = 2, MORPH_TARGETS = 2 };
static const vec3_t MORPH_POSITION = {-1, -0.5f, -4};
static const float MORPH_EXTENDED_RADIUS = 3;

typedef struct {
    scene_t scene;
    camera_t camera;
    size_t node;
    gltf_asset_t *asset;
    gltf_gpu_t *gpu;
} morph_test_t;

/* Build one white triangle facing the camera. Caller releases partial state. */
static gpu_status_t morph_init(morph_test_t *test, const game_t *game);

/* Count bright pixels on the black background. */
static size_t morph_coverage(const gpu_frame_t *frame);

/* Replace the borrowed mesh pose and rebind its bounds and revision. */
static gpu_status_t morph_bind(morph_test_t *test, const game_t *game, float weight);

/* Return a full-size unlit pass over the borrowed fixture. */
static render_pass_t morph_pass(const morph_test_t *test);

/* Check that an in-place edit clears a settled silhouette on the next draw. */
static gpu_status_t morph_temporal(morph_test_t *test, game_t *game);

/* Rebind this frame's bounds before drawing into borrowed pixels. */
static gpu_status_t morph_capture(morph_test_t *test, gpu_frame_t *out, game_t *game, float weight);

/* Extend one corner to triple the coverage, then restore the exact original frame. */
static gpu_status_t morph_compare(morph_test_t *test, game_t *game);

gpu_status_t gpu_check_morph(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    morph_test_t *test = calloc(1, sizeof(*test));
    if (!test)
        return GPU_ERR_ALLOC;
    gpu_status_t status = morph_init(test, game);
    if (status == GPU_OK)
        status = morph_compare(test, game);
    if (status == GPU_OK)
        status = morph_temporal(test, game);
    gltf_gpu_destroy(test->gpu);
    gltf_asset_destroy(test->asset);
    free(test);
    printf("%s animated morph coverage (%d)\n", status == GPU_OK ? "PASS" : "FAIL", status);
    return status;
}

static gpu_status_t morph_init(morph_test_t *test, const game_t *game)
{
    assert(test && game);
    char path[PATH_BYTES] = {0};
    if (gpu_asset_path(path, sizeof(path), "assets/morph.gltf") != GPU_OK ||
        gltf_asset_create(&test->asset, path) != GLTF_OK ||
        gltf_gpu_create(&test->gpu, test->asset) != GLTF_OK)
        return GPU_ERR_ASSET;
    scene_t *scene = &test->scene;
    if (gpu_scene_init(scene, &test->camera, game) != GPU_OK ||
        scene_add(scene, &test->node, NN_NONE) != SCENE_OK ||
        scene_set_position(scene, test->node, MORPH_POSITION) != SCENE_OK)
        return GPU_ERR_SCENE;
    return GPU_OK;
}

static size_t morph_coverage(const gpu_frame_t *frame)
{
    assert(frame);
    size_t pixels = 0;
    for (size_t i = 0; i < GPU_PIXELS; i++)
        pixels += frame->pixels[i][0] > MORPH_BRIGHT;
    return pixels;
}

static gpu_status_t morph_bind(morph_test_t *test, const game_t *game, float weight)
{
    assert(test && game);
    gltf_morph_pose_t pose = {.count = MORPH_TARGETS, .weights = {0, weight}};
    mesh_t mesh = {0};
    if (gltf_gpu_morph(test->gpu, &mesh, &pose) != GLTF_OK)
        return GPU_ERR_ASSET;
    if (mesh.radius_m != (weight == 1 ? MORPH_EXTENDED_RADIUS : 1))
        return GPU_ERR_SCENE;
    scene_t *scene = &test->scene;
    if (scene_set_drawable(scene, test->node, mesh, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    return GPU_OK;
}

static render_pass_t morph_pass(const morph_test_t *test)
{
    assert(test);
    return (render_pass_t){
        .scene = &test->scene, .camera = &test->camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {0, 0, -1}, .ambient = 1, .exposure = 1, .tone = RENDER_TONE_NONE}
    };
}

static gpu_status_t morph_capture(morph_test_t *test, gpu_frame_t *out, game_t *game, float weight)
{
    assert(test && out && game);
    gpu_status_t status = morph_bind(test, game, weight);
    if (status != GPU_OK)
        return status;
    render_pass_t pass = morph_pass(test);
    return gpu_read_pass(&game->renderer, out, &pass);
}

static gpu_status_t morph_temporal(morph_test_t *test, game_t *game)
{
    assert(test && game);
    /* At the middle scanline the right edge retreats from x=183 to x=137. */
    enum { CENTRE = GPU_HEIGHT / 2 * GPU_WIDTH + GPU_WIDTH / 2, WARMUP = 16 };
    const size_t tip = CENTRE + 8;
    const size_t inside = CENTRE - 32;
    gpu_status_t status = morph_bind(test, game, 1);
    if (status != GPU_OK)
        return status;
    render_pass_t pass = morph_pass(test);
    pass.temporal = true;
    pass.motion_vectors = true;
    pass.supersample = true;
    pass.reset_history = true;
    renderer_t *renderer = &game->renderer;
    for (size_t i = 0; i < WARMUP; ++i) {
        if (render_draw(renderer, &pass) != RENDER_OK)
            return GPU_ERR_RENDER;
        pass.reset_history = false;
    }
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK)
        return GPU_ERR_RENDER;
    if (!renderer->temporal.used || game->baseline.pixels[tip][0] <= MORPH_BRIGHT)
        return GPU_ERR_PICTURE;
    status = morph_bind(test, game, 0);
    if (status != GPU_OK)
        return status;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK)
        return GPU_ERR_RENDER;
    printf("Morph: vacated red %d\n", game->candidate.pixels[tip][0]);
    bool cleared = game->candidate.pixels[tip][0] <= 2;
    return cleared && game->candidate.pixels[inside][0] > MORPH_BRIGHT ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t morph_compare(morph_test_t *test, game_t *game)
{
    assert(test && game);
    gpu_status_t status = morph_capture(test, &game->baseline, game, 0);
    if (status != GPU_OK)
        return status;
    status = morph_capture(test, &game->candidate, game, 1);
    if (status != GPU_OK)
        return status;
    size_t base = morph_coverage(&game->baseline);
    if (!base || morph_coverage(&game->candidate) < MORPH_MIN_RATIO * base)
        return GPU_ERR_PICTURE;
    status = morph_capture(test, &game->candidate, game, 0);
    if (status != GPU_OK)
        return status;
    bool same = memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
    return same ? GPU_OK : GPU_ERR_PICTURE;
}
