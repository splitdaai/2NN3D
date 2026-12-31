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
    bool mirror;
} gpu_depth_trial_t;

/* Upload the quad once. The required fixture releases it even on failure. */
static bool gpu_depth_upload(gpu_depth_t *fixture);

/* Populate required live fixture with two walls and a stack of red squares. */
static bool gpu_depth_place(gpu_depth_t *fixture, const game_t *game);

/* Place a side mirror, an exposed blue marker and a back-facing panel. */
static bool gpu_depth_mirror(gpu_depth_t *fixture, planar_surface_t *mirror);

/* Add a tinted copy of the uploaded quad. Capture its reference only when requested. */
static bool gpu_depth_card(gpu_depth_t *fixture, nn_ref_t *ref, mat4_t pose, vec3_t tint);

/* Require the reflected red stack and the directly visible blue marker in one frame. */
static bool gpu_depth_colors(const gpu_frame_t *frame);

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
        {.offset = 1.1f, .samples = 4},
        {.offset = 0.8f, .hidden = GPU_DEPTH_HIDDEN, .mirror = true}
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
    planar_surface_t mirror = {.normal = {0, 0, 1}, .strength = 1, .preset = PLANAR_ULTRA};
    if (trial.mirror && !gpu_depth_mirror(fixture, &mirror))
        return false;
    scene_update(scene);
    render_pass_t pass = {
        .scene = scene, .camera = &fixture->camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .samples = trial.samples, .planar = trial.mirror ? &mirror : NULL,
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
           (!trial.mirror || gpu_depth_colors(&game->candidate)) &&
           pixel[0] > 240 && (hidden ? pixel[1] > 240 : pixel[1] < 10);
}

static bool gpu_depth_mirror(gpu_depth_t *fixture, planar_surface_t *mirror)
{
    assert(fixture && mirror);
    /* The virtual eye at x=5.2 sees the red stack past the right wall.
     * Halfway to the blue marker, a backwards panel gains positive winding
     * under reflection. Filtering the main queue there would erase the marker. */
    vec3_t white = vec_make(1, 1, 1);
    mat4_t side = mat_from_trs(vec_make(2.6f, 0, -5), vec_make(0, -MAT_PI / 2, 0), white);
    mat4_t marker = mat_from_trs(vec_make(0, 3, -10), vec_zero(), vec_make(0.2f, 0.2f, 0.2f));
    mat4_t back = mat_from_trs(vec_make(2.6f, 1.5f, -5), vec_make(0, MAT_PI, 0),
                               vec_make(0.8f, 0.8f, 0.8f));
    depth_source_t *sources = fixture->pyramid.sources;
    sources[GPU_DEPTH_WALLS] = sources[0];
    return gpu_depth_card(fixture, &mirror->node, side, white) &&
           gpu_depth_card(fixture, NULL, marker, vec_make(0, 0, 1)) &&
           gpu_depth_card(fixture, &sources[GPU_DEPTH_WALLS].node, back, white);
}

static bool gpu_depth_card(gpu_depth_t *fixture, nn_ref_t *ref, mat4_t pose, vec3_t tint)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    size_t wall = fixture->pyramid.sources[0].node.slot;
    texture_t white = scene->nodes[wall].texture;
    scene_material_t material = scene_material_default();
    material.tint = tint;
    size_t node = NN_NONE;
    return scene_add(scene, &node, NN_NONE) == SCENE_OK &&
           scene_set_drawable(scene, node, fixture->quad, white) == SCENE_OK &&
           scene_set_local(scene, node, pose) == SCENE_OK &&
           scene_set_material(scene, node, material) == SCENE_OK &&
           (!ref || scene_capture_ref(scene, ref, node) == SCENE_OK);
}

static bool gpu_depth_colors(const gpu_frame_t *frame)
{
    assert(frame);
    size_t reflected = 0;
    size_t marker = 0;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        const uint8_t *p = frame->pixels[i];
        if (p[0] > 240 && p[1] < 10 && p[2] < 10)
            ++reflected;
        if (p[0] < 10 && p[1] < 10 && p[2] > 240)
            ++marker;
    }
    printf("Depth mirror %zu reflected red pixels, %zu direct blue pixels\n", reflected, marker);
    return reflected > 10 && marker > 10;
}
