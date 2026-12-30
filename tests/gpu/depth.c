/* depth.c: two overlapping panels hide a red stack until the walls slide apart. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum { GPU_DEPTH_WALLS = 2, GPU_DEPTH_HIDDEN = 16 };

/* The one quad upload is shared by the two walls plus the entire stack behind them. */
typedef struct {
    depth_pyramid_t pyramid;
    scene_t scene;
    camera_t camera;
    mesh_t quad;
} gpu_depth_t;

typedef struct {
    float offset;
    size_t hidden;
    uint8_t samples;
} gpu_depth_trial_t;

/* Upload the quad once. The required fixture releases it even on failure. */
static bool gpu_depth_upload(gpu_depth_t *fixture);

/* Populate required live fixture with two walls and a stack of red squares. */
static bool gpu_depth_place(gpu_depth_t *fixture, const game_t *game);

/* Require pixel identity with precisely the expected reduction in colour draws. */
static bool gpu_depth_pair(gpu_depth_t *fixture, game_t *game, gpu_depth_trial_t trial);

gpu_status_t gpu_check_depth(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    gpu_depth_t *fixture = calloc(1, sizeof(*fixture));
    if (!fixture)
        return GPU_ERR_ALLOC;
    static const gpu_depth_trial_t trials[] = {
        {.offset = 0.8f, .hidden = GPU_DEPTH_HIDDEN}, {.offset = 1.1f},
        {.offset = 0.8f, .hidden = GPU_DEPTH_HIDDEN, .samples = 4},
        {.offset = 1.1f, .samples = 4}
    };
    bool passed = gpu_depth_upload(fixture) && gpu_depth_place(fixture, game);
    for (size_t i = 0; passed && i < sizeof(trials) / sizeof(trials[0]); ++i) {
        passed = gpu_depth_pair(fixture, game, trials[i]);
    }
    mesh_deinit(&fixture->quad);
    free(fixture);
    return passed ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_depth_upload(gpu_depth_t *fixture)
{
    assert(fixture);
    mesh_vertex_t vertices[] = {
        {.px = -1, .py = -1, .nz = 1}, {.px = 1, .py = -1, .nz = 1, .u = 1},
        {.px = 1, .py = 1, .nz = 1, .u = 1, .v = 1}, {.px = -1, .py = 1, .nz = 1, .v = 1}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    mesh_cpu_t cpu = {.vertices = vertices, .indices = indices,
                      .vertex_count = 4, .index_count = 6};
    return mesh_upload(&fixture->quad, &cpu) == MESH_OK &&
           depth_capture(fixture->pyramid.sources, fixture->quad, &cpu) == DRAW_OK;
}

static bool gpu_depth_place(gpu_depth_t *fixture, const game_t *game)
{
    assert(fixture && game);
    scene_t *scene = &fixture->scene;
    if (gpu_scene_init(scene, &fixture->camera, game) != GPU_OK)
        return false;
    depth_source_t *walls = fixture->pyramid.sources;
    walls[1] = walls[0];
    scene_material_t red = scene_material_default();
    red.tint = vec_make(1, 0, 0);
    size_t node = NN_NONE;
    for (size_t i = 0; i < GPU_DEPTH_WALLS; ++i) {
        if (scene_add(scene, &node, NN_NONE) != SCENE_OK ||
            scene_set_drawable(scene, node, fixture->quad, game->white) != SCENE_OK ||
            scene_capture_ref(scene, &walls[i].node, node) != SCENE_OK)
            return false;
    }
    for (size_t i = 0; i < GPU_DEPTH_HIDDEN; ++i) {
        vec3_t offset = vec_make(0, 0, -10 - (float)i);
        if (scene_add(scene, &node, NN_NONE) != SCENE_OK ||
            scene_set_drawable(scene, node, fixture->quad, game->white) != SCENE_OK ||
            scene_set_material(scene, node, red) != SCENE_OK ||
            scene_set_scale(scene, node, vec_make(0.65f, 0.65f, 0.65f)) != SCENE_OK ||
            scene_set_position(scene, node, offset) != SCENE_OK)
            return false;
    }
    return true;
}

static bool gpu_depth_pair(gpu_depth_t *fixture, game_t *game, gpu_depth_trial_t trial)
{
    assert(fixture && game);
    scene_t *scene = &fixture->scene;
    depth_source_t *walls = fixture->pyramid.sources;
    float offset = trial.offset;
    size_t hidden = trial.hidden;
    if (scene_set_position(scene, walls[0].node.slot, vec_make(-offset, 0, -4)) != SCENE_OK ||
        scene_set_position(scene, walls[1].node.slot, vec_make(offset, 0, -4)) != SCENE_OK)
        return false;
    scene_update(scene);
    render_pass_t pass = {
        .scene = scene, .camera = &fixture->camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .samples = trial.samples,
        .env = {.ambient = 1, .light_dir = {0, 0, -1}, .exposure = 1, .tone = RENDER_TONE_NONE}
    };
    renderer_t *renderer = &game->renderer;
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK)
        return false;
    uint64_t before = renderer->stats.draw_calls;
    pass.depth_pyramid = &fixture->pyramid;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    uint64_t after = renderer->stats.draw_calls;
    size_t centre = (GPU_HEIGHT / 2) * GPU_WIDTH + GPU_WIDTH / 2;
    bool identical = !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
    const uint8_t *pixel = game->baseline.pixels[centre];
    printf("Depth pyramid %" PRIu64 " to %" PRIu64 " draws, exact %d\n", before, after, identical);
    return identical && before == after + hidden && fixture->pyramid.hidden == hidden &&
           pixel[0] > 240 && (hidden ? pixel[1] > 240 : pixel[1] < 10);
}
