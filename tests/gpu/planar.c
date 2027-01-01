/* A blue mirror at -3 reflects a red card behind the eye. A nearer green card
 * behind the mirror would cover the red one without world-space clipping. */

#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum { PLANAR_CENTER = (GPU_HEIGHT / 2) * GPU_WIDTH + GPU_WIDTH / 2, PLANAR_OBJECTS = 3 };
static const scene_material_t PLANAR_RED = {.tint = {1, 0, 0}};
static const scene_material_t PLANAR_GREEN = {.tint = {0, 1, 0}};
static const scene_material_t PLANAR_BLUE = {.tint = {0, 0, 1}};

typedef struct {
    renderer_t renderer;
    gpu_quad_t quad;
    planar_surface_t surface;
    render_pass_t pass;
    gpu_frame_t *frame;
    gpu_frame_t baseline;
    size_t card;
    size_t clipped;
    draw_commands_t commands;
} planar_test_t;

/* Build a mirror and two single-sided cards using one uploaded quad. */
static bool planar_setup(planar_test_t *test, game_t *game);

/* Turn a small copy of the quad toward the mirror at the given world Z. */
static bool planar_card(planar_test_t *test, size_t *node, float z, scene_material_t material);

/* A stationary reflected card follows a rebake in the same field and a gain change. */
static bool planar_lighting(planar_test_t *test);

/* Reflect a fixed instance and refresh only after a successful colour update. */
static bool planar_tints(planar_test_t *test);

/* Expect one saturated channel at centre. GPU_RGB requests black in every channel. */
static bool planar_sample(planar_test_t *test, size_t channel, uint64_t captures);

/* Look for a newly filtered red edge when the reused image moves under a small yaw. */
static bool planar_turn(planar_test_t *test);

/* Compare all presets and change a colour in place with a stationary eye. */
static bool planar_images(planar_test_t *test);

/* Hide the mirror behind the eye and return to the saved view. */
static bool planar_hidden(planar_test_t *test);

/* Shift the reflected edge first by moving its card, then by moving the mirror. */
static bool planar_motion(planar_test_t *test);

/* Verify that refitting the cascades does not defeat subpixel reuse. */
static bool planar_fitted(planar_test_t *test);

/* Check the three actual GL names on resize, bypass and re-enable. */
static bool planar_resize(planar_test_t *test);

/* Count colour, framebuffer and depth names saved before replacement. */
static size_t planar_live(render_target_t target);

/* Move one white cubemap from sky to probe. The reflected background must turn black. */
static bool planar_sky(planar_test_t *test);

/* Keep the same reflected view for occlusion, repeated cards and command replay. */
static bool planar_occlusion(planar_test_t *test, game_t *game);

/* A moving reflected copy must refresh without a camera or node edit. */
static bool planar_repeat(planar_test_t *test, gpu_frame_t *previous);

/* Compare fresh captures with and without recorded transforms for an off-plane drawable. */
static bool planar_commands(planar_test_t *test, game_t *game);

/* Distinguish all three sources and ensure disabled output and storage are restored. */
static bool planar_hybrid(planar_test_t *test);

/* A tilted normal fades a green planar reflection into red sky ambient. */
static bool planar_tilt(planar_test_t *test);

/* A red card and blue mirror need the same light in two different shader programs. */
static bool planar_lit_pair(planar_test_t *test);

/* The green blocker faces the mirror only. The screen ray reaches the visible red card. */
static bool planar_grazing(planar_test_t *test);

/* A screen-exiting ray must not sample the last texel repeatedly. */
static bool planar_offscreen(planar_test_t *test);

/* Reject a foreground silhouette even though the projected ray crosses its depth. */
static bool planar_foreground(planar_test_t *test);

gpu_status_t gpu_check_planar(game_t *game)
{
    planar_test_t *test = calloc(1, sizeof(*test));
    if (!test)
        return GPU_ERR_ALLOC;
    gpu_status_t status = GPU_ERR_RENDER;
    if (render_init(&test->renderer) == RENDER_OK && planar_setup(test, game))
        status = planar_images(test) && planar_resize(test) && planar_lighting(test) &&
                 planar_tints(test) && planar_occlusion(test, game) && planar_hybrid(test) ?
                 GPU_OK : GPU_ERR_PICTURE;
    render_target_t target = test->renderer.planar.target;
    render_target_t snapshot = test->renderer.planar.snapshot;
    render_deinit(&test->renderer);
    mesh_deinit(&test->quad.mesh);
    if (planar_live(target) || planar_live(snapshot) || test->renderer.target_objects ||
        !render_device_is_ok())
        status = GPU_ERR_RENDER;
    free(test);
    return status;
}

static bool planar_setup(planar_test_t *test, game_t *game)
{
    gpu_quad_t *quad = &test->quad;
    if (gpu_quad_init(quad, game, vec_make(2, 1, -3)) != GPU_OK)
        return false;
    test->frame = &game->candidate;
    test->surface = (planar_surface_t){.point = {0, 0, -3}, .normal = {0, 0, 1}, .strength = 1};
    test->pass = (render_pass_t){
        .scene = &quad->scene, .camera = &quad->camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.ambient = 1, .exposure = 1, .tone = RENDER_TONE_NONE, .light_dir = {0, -1, 0}}
    };
    return scene_capture_ref(&quad->scene, &test->surface.node, quad->surface) == SCENE_OK &&
           scene_set_material(&quad->scene, quad->surface, PLANAR_BLUE) == SCENE_OK &&
           planar_card(test, &test->card, 1, PLANAR_RED) &&
           planar_card(test, &test->clipped, -4, PLANAR_GREEN);
}

static bool planar_card(planar_test_t *test, size_t *node, float z, scene_material_t material)
{
    scene_t *scene = &test->quad.scene;
    texture_t white = scene->nodes[test->quad.surface].texture;
    mat4_t pose = mat_from_trs(vec_make(0, 0, z - 0.75f), vec_make(0, MAT_PI, 0),
                                vec_make(0.25f, 0.25f, 0.25f));
    return scene_add(scene, node, NN_NONE) == SCENE_OK &&
           scene_set_drawable(scene, *node, test->quad.mesh, white) == SCENE_OK &&
           scene_set_local(scene, *node, pose) == SCENE_OK &&
           scene_set_material(scene, *node, material) == SCENE_OK;
}

static bool planar_sample(planar_test_t *test, size_t channel, uint64_t captures)
{
    scene_update(&test->quad.scene);
    if (gpu_read_pass(&test->renderer, test->frame, &test->pass) != GPU_OK ||
        test->renderer.planar.captures != captures)
        return false;
    int32_t width = test->pass.width_px;
    int32_t centre = width * (test->pass.height_px / 2) + width / 2;
    const uint8_t *pixel = test->frame->pixels[centre];
    for (size_t i = 0; i < GPU_RGB; i++) {
        if (i == channel ? pixel[i] < 250 : pixel[i] > 3)
            return false;
    }
    return true;
}

static bool planar_lighting(planar_test_t *test)
{
    indirect_field_t field = {.center.z = 1, .spacing_m = 1};
    indirect_t light = {.field = &field, .baked = 1};
    test->pass.indirect = &light;
    test->pass.env.ambient = 0;
    uint64_t first = test->renderer.planar.captures + 1;
    bool dark = planar_sample(test, GPU_RGB, first) && planar_sample(test, GPU_RGB, first);
    /* Only the reflected card is green. Give every probe unit green irradiance. */
    for (size_t i = 0; i < INDIRECT_PROBES; i++)
        field.coefficients[(i * INDIRECT_CHANNELS + 1) * INDIRECT_TERMS] = 1;
    bool rebaked = planar_sample(test, 1, first + 1) && planar_sample(test, 1, first + 1);
    light.baked = 0;
    bool disabled = planar_sample(test, GPU_RGB, first + 2);
    test->pass.indirect = NULL;
    test->pass.env.ambient = 1;
    return dark && rebaked && disabled;
}

static bool planar_tints(planar_test_t *test)
{
    instance_t item = {
        .position.z = -0.25f, .yaw_rad = MAT_PI, .scale = 0.25f, .tint = PLANAR_BLUE.tint
    };
    instance_cell_t cell = {.centre = item.position, .max_scale = item.scale, .count = 1};
    render_tints_t tints = {0};
    render_batch_t batch = {
        .mesh = test->quad.mesh, .texture = test->quad.scene.nodes[test->quad.surface].texture,
        .material = {.tint = {1, 1, 1}}, .tints = &tints, .count = 1,
        .cells = &cell, .cell_count = 1
    };
    test->pass.batches = &batch;
    test->pass.batch_count = 1;
    uint64_t first = test->renderer.planar.captures + 1;
    bool ok = render_tints_init(&tints, &item, 1) == RENDER_OK &&
              planar_sample(test, 2, first) &&
              render_tints_update(&tints, 1, &PLANAR_RED.tint, 1) == RENDER_ERR_ARG &&
              planar_sample(test, 2, first) &&
              render_tints_update(&tints, 0, &PLANAR_RED.tint, 1) == RENDER_OK &&
              planar_sample(test, 0, first + 1) && planar_sample(test, 0, first + 1);
    test->pass.batches = NULL;
    test->pass.batch_count = 0;
    render_tints_deinit(&tints);
    return ok;
}

static bool planar_turn(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    size_t eye = test->quad.camera.node.slot;
    if (scene_set_local(scene, eye, mat_rotate_y(0.0008f)) != SCENE_OK ||
        !planar_sample(test, 0, 1))
        return false;
    /* The original edge lies between two pixels. A stationary screen-space copy
     * has no intermediate red here. Reprojection shifts the edge about 0.15 px. */
    for (size_t i = PLANAR_CENTER - 20; i <= PLANAR_CENTER + 20; i++) {
        uint8_t red = test->frame->pixels[i][0];
        if (red > 20 && red < 245)
            return true;
    }
    return false;
}

static bool planar_images(planar_test_t *test)
{
    if (!planar_sample(test, 2, 0) || test->renderer.planar.target.color)
        return false;
    test->pass.planar = &test->surface;
    if (!planar_sample(test, 0, 1) || !planar_hidden(test) || !planar_turn(test))
        return false;
    render_target_t target = test->renderer.planar.target;
    scene_t *scene = &test->quad.scene;
    size_t eye = test->quad.camera.node.slot;
    test->surface.preset = PLANAR_PERFORMANCE;
    if (scene_set_local(scene, eye, mat_rotate_y(0.0017f)) != SCENE_OK ||
        !planar_sample(test, 0, 1))
        return false;
    test->surface.preset = PLANAR_QUALITY;
    if (!planar_sample(test, 0, 2) ||
        scene_set_material(scene, test->card, PLANAR_GREEN) != SCENE_OK ||
        !planar_sample(test, 1, 3))
        return false;
    test->surface.revision++;
    if (!planar_sample(test, 1, 4))
        return false;
    test->surface.preset = PLANAR_ULTRA;
    return planar_sample(test, 1, 5) && planar_sample(test, 1, 6) &&
           target.width_px == GPU_WIDTH && target.height_px == GPU_HEIGHT &&
           test->renderer.planar.target.color == target.color &&
           planar_live(target) == PLANAR_OBJECTS;
}

static bool planar_hidden(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    size_t eye = test->quad.camera.node.slot;
    render_target_t target = test->renderer.planar.target;
    if (scene_set_local(scene, eye, mat_translate(vec_make(0, 0, -5))) != SCENE_OK)
        return false;
    scene_update(scene);
    return gpu_read_pass(&test->renderer, test->frame, &test->pass) == GPU_OK &&
           planar_live(target) == PLANAR_OBJECTS && test->renderer.planar.captures == 1 &&
           scene_set_local(scene, eye, mat_identity()) == SCENE_OK &&
           planar_sample(test, 0, 1) && planar_live(target) == PLANAR_OBJECTS;
}

static bool planar_motion(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    size_t eye = test->quad.camera.node.slot;
    uint64_t seen = test->renderer.planar.captures;
    test->pass.width_px = GPU_WIDTH;
    test->pass.height_px = GPU_HEIGHT;
    /* At 7 m virtual depth the right edge moves from 13 to 23 px off centre.
     * Bringing the mirror 1.5 m closer cuts that depth to 4 m, reaching 40 px. */
    size_t near_edge = PLANAR_CENTER + 18;
    size_t far_edge = PLANAR_CENTER + 31;
    if (scene_set_local(scene, eye, mat_identity()) != SCENE_OK ||
        scene_set_material(scene, test->card, PLANAR_RED) != SCENE_OK ||
        !planar_sample(test, 0, seen + 1) || test->frame->pixels[near_edge][0] > 3)
        return false;
    mat4_t shift = mat_translate(vec_make(0.35f, 0, 0));
    mat4_t card = mat_mul(shift, scene->nodes[test->card].local);
    if (scene_set_local(scene, test->card, card) != SCENE_OK ||
        !planar_sample(test, 0, seen + 2) || test->frame->pixels[near_edge][0] < 250 ||
        test->frame->pixels[far_edge][0] > 3)
        return false;
    mat4_t mirror = mat_translate(vec_make(0, 0, 1.5f));
    return scene_set_local(scene, test->quad.surface, mirror) == SCENE_OK &&
           planar_sample(test, 0, seen + 3) && test->frame->pixels[far_edge][0] >= 250;
}

static bool planar_fitted(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    size_t eye = test->quad.camera.node.slot;
    uint64_t seen = test->renderer.planar.captures;
    test->pass.env.light_dir = vec_normalize(vec_make(1, -1, 0));
    test->pass.env.shadow = (shadow_cfg_t){
        .cascades = 2, .strength = 1, .distance_m = 8, .size_px = SHADOW_DEFAULT_SIZE / 2
    };
    bool reused = planar_sample(test, 0, seen + 1) &&
                  scene_set_local(scene, eye, mat_rotate_y(0.0008f)) == SCENE_OK &&
                  planar_sample(test, 0, seen + 1);
    test->pass.env.shadow = (shadow_cfg_t){0};
    return reused && scene_set_material(scene, test->card, PLANAR_GREEN) == SCENE_OK;
}

static bool planar_resize(planar_test_t *test)
{
    render_target_t old = test->renderer.planar.target;
    test->pass.width_px /= GPU_HALF_SIZE_DIVISOR;
    test->pass.height_px /= GPU_HALF_SIZE_DIVISOR;
    test->pass.force_rgba8 = true;
    if (!planar_sample(test, 1, 7) || planar_live(old))
        return false;
    render_target_t smaller = test->renderer.planar.target;
    if (smaller.floating || smaller.width_px != test->pass.width_px ||
        smaller.height_px != test->pass.height_px || planar_live(smaller) != PLANAR_OBJECTS)
        return false;
    test->surface.strength = 0;
    if (!planar_sample(test, 2, 7) || planar_live(smaller))
        return false;
    test->surface.strength = 1;
    test->surface.preset = PLANAR_QUALITY;
    /* The rear card is green. A red reflection after an opaque view proves that
     * clipping is active again, even though all three materials are opaque. */
    scene_t *scene = &test->quad.scene;
    if (scene_set_material(scene, test->card, PLANAR_RED) != SCENE_OK ||
        !planar_sample(test, 0, 8) ||
        scene_set_material(scene, test->card, PLANAR_GREEN) != SCENE_OK)
        return false;
    return planar_sample(test, 1, 9) &&
           planar_live(test->renderer.planar.target) == PLANAR_OBJECTS && planar_sky(test) &&
           planar_motion(test) && planar_fitted(test);
}

static size_t planar_live(render_target_t target)
{
    if (target.depth_texture)
        return render_device_count_objects(target.color, target.framebuffer, 0) +
               render_device_count_objects(target.depth, 0, 0);
    return render_device_count_objects(target.color, target.framebuffer, target.depth);
}

static bool planar_sky(planar_test_t *test)
{
    char white[PATH_BYTES] = {0};
    if (gpu_asset_path(white, sizeof(white), "assets/white.ppm") != GPU_OK)
        return false;
    const char *paths[TEXTURE_CUBE_FACES] = {0};
    for (size_t i = 0; i < TEXTURE_CUBE_FACES; i++)
        paths[i] = white;
    skybox_t cube = skybox_empty();
    if (skybox_load(&cube, paths) != SKYBOX_OK)
        return false;
    int32_t width = test->pass.width_px;
    int32_t edge = width * (test->pass.height_px / 2) + width / 2 + 20;
    uint64_t seen = test->renderer.planar.captures;
    test->pass.env.sky_intensity = 1;
    test->pass.env.reflection_strength = 1;
    test->pass.sky = &cube;
    bool bright = planar_sample(test, 1, seen + 1) && test->frame->pixels[edge][0] > 250;
    test->pass.sky = NULL;
    test->pass.reflection_probe = &cube;
    bool dark = planar_sample(test, 1, seen + 2) && test->frame->pixels[edge][0] < 3;
    bool filtered = skybox_prepare_lighting(&cube) == SKYBOX_OK &&
                    planar_sample(test, 1, seen + 3) && planar_sample(test, 1, seen + 3);
    test->pass.reflection_probe = NULL;
    test->pass.env.sky_intensity = 0;
    test->pass.env.reflection_strength = 0;
    skybox_deinit(&cube);
    return bright && dark && filtered;
}

static bool planar_occlusion(planar_test_t *test, game_t *game)
{
    scene_t *scene = &test->quad.scene;
    size_t eye = test->quad.camera.node.slot;
    mat4_t saved_eye = scene->nodes[eye].local;
    mat4_t saved_mirror = scene->nodes[test->quad.surface].local;
    mat4_t saved_card = scene->nodes[test->card].local;
    scene_material_t material = scene->nodes[test->card].material;
    /* Fit the reflected card inside the first triangle. Keep its world Z at -3 with a
     * small local depth term so the projection's cancellation guard accepts the face. */
    mat4_t mirror = mat_from_trs(vec_make(-0.5f, 0.25f, -2.25f), vec_make(0, 0, 0),
                                  vec_make(1, 1, 0.25f));
    mat4_t card = mat_from_trs(vec_make(0, 0, 0.76f), vec_make(0, MAT_PI, 0),
                                vec_make(0.08f, 0.08f, 0.08f));
    if (scene_set_local(scene, eye, mat_identity()) != SCENE_OK ||
        scene_set_local(scene, test->quad.surface, mirror) != SCENE_OK ||
        scene_set_local(scene, test->card, card) != SCENE_OK ||
        scene_set_material(scene, test->card, PLANAR_RED) != SCENE_OK)
        return false;
    draw_occluder_t face = {
        .node = test->surface.node, .vao = test->quad.mesh.vao,
        .triangle = {{-2, -1, -3}, {2, -1, -3}, {2, 1, -3}}
    };
    test->pass.occluder = &face;
    bool reflected = planar_sample(test, 0, test->renderer.planar.captures + 1);
    test->pass.occluder = NULL;
    if (!reflected || !planar_repeat(test, &game->baseline) || !planar_commands(test, game))
        return false;
    test->pass.commands = NULL;
    test->pass.time_s = 0;
    return scene_set_local(scene, eye, saved_eye) == SCENE_OK &&
           scene_set_local(scene, test->quad.surface, saved_mirror) == SCENE_OK &&
           scene_set_local(scene, test->card, saved_card) == SCENE_OK &&
           scene_set_material(scene, test->card, material) == SCENE_OK;
}

static bool planar_hybrid(planar_test_t *test)
{
    renderer_t *renderer = &test->renderer;
    if (renderer->hybrid_mesh.shader.program || renderer->planar.snapshot.framebuffer)
        return false;
    test->surface.preset = PLANAR_ULTRA;
    test->pass.env.sky_ambient = vec_make(1, 0, 0);
    if (!planar_sample(test, 1, renderer->planar.captures + 1))
        return false;
    test->baseline = *test->frame;
    test->pass.hybrid_reflections = true;
    /* The card behind the camera remains green via planar fallback. The full-screen
     * panel's left edge has almost no valid capture footprint and uses red ambient. */
    size_t left = PLANAR_CENTER - GPU_WIDTH / 2;
    if (!planar_sample(test, 1, renderer->planar.captures + 1) ||
        test->frame->pixels[left][0] < 245 || test->frame->pixels[left][1] > 3)
        return false;
    render_target_t snapshot = renderer->planar.snapshot;
    test->pass.hybrid_reflections = false;
    if (!snapshot.depth_texture || planar_live(snapshot) != PLANAR_OBJECTS ||
        !planar_sample(test, 1, renderer->planar.captures + 1) || planar_live(snapshot) ||
        memcmp(test->frame, &test->baseline, sizeof(test->baseline)) != 0)
        return false;
    test->pass.hybrid_reflections = true;
    if (!planar_tilt(test))
        return false;
    test->pass.env.sky_ambient = vec_zero();
    return planar_lit_pair(test) && planar_grazing(test) && planar_foreground(test) &&
           planar_offscreen(test);
}

static bool planar_tilt(planar_test_t *test)
{
    /* About 37 degrees off normal. Both rays point toward the eye, so neither
     * can pick up a screen-space hit instead of the fallback. */
    const uint8_t pixel[] = {204, 128, 230, 255};
    texture_rgba8_t image = {
        .pixels = pixel, .bytes = sizeof(pixel), .width_px = 1, .height_px = 1
    };
    scene_material_t material = PLANAR_BLUE;
    material.ggx = true;
    if (texture_upload_rgba(&material.normal_map, image, TEXTURE_LINEAR) != TEXTURE_OK)
        return false;
    scene_t *scene = &test->quad.scene;
    size_t mirror = test->quad.surface;
    uint64_t seen = test->renderer.planar.captures;
    bool flat = scene_set_material(scene, mirror, material) == SCENE_OK &&
                planar_sample(test, 1, seen + 1);
    material.normal_scale = 1;
    bool tilted = scene_set_material(scene, mirror, material) == SCENE_OK &&
                  planar_sample(test, 0, seen + 2);
    bool restored = scene_set_material(scene, mirror, PLANAR_BLUE) == SCENE_OK;
    texture_deinit(&material.normal_map);
    return flat && tilted && restored;
}

static bool planar_lit_pair(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    size_t card = test->clipped;
    mat4_t pose = mat_from_trs(vec_make(0.45f, 0, -0.7f), vec_zero(),
                               vec_make(0.1f, 0.1f, 0.1f));
    if (scene_set_local(scene, card, pose) != SCENE_OK ||
        scene_set_material(scene, card, PLANAR_RED) != SCENE_OK)
        return false;
    /* The reflected green card stays dark under magenta light. Only the direct
     * component of the half-strength mirror can turn its centre blue. */
    light_t light = {.color = {1, 0, 1}, .intensity = 8, .range_m = 8};
    test->surface.strength = 0.5f;
    test->pass.env.ambient = 0;
    test->pass.scene_percent = 75;
    uint64_t seen = test->renderer.planar.captures;
    size_t right = PLANAR_CENTER + 84;
    bool dark = planar_sample(test, GPU_RGB, seen + 1) && test->frame->pixels[right][0] < 3;
    test->pass.local_lights = (light_list_t){.lights = &light, .count = 1};
    bool lit = planar_sample(test, 2, seen + 2) && test->frame->pixels[right][0] > 250;
    test->pass.local_lights = (light_list_t){0};
    test->pass.env.ambient = 1;
    test->pass.scene_percent = 0;
    test->surface.strength = 1;
    const render_target_t *copy = &test->renderer.planar.snapshot;
    return dark && lit && copy->width_px == test->renderer.scene_target.width_px &&
           copy->height_px == test->renderer.scene_target.height_px &&
           scene_set_material(scene, card, PLANAR_GREEN) == SCENE_OK;
}

static bool planar_grazing(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    mat4_t pivot = mat_translate(vec_make(0, 0, 3));
    mat4_t start = mat_translate(vec_make(0, 0, -3));
    mat4_t mirror = mat_mul(start, mat_mul(mat_rotate_y(1.22f), pivot));
    mat4_t red = mat_from_trs(vec_make(1.29f, 0, -4.53f), vec_zero(),
                               vec_make(0.27f, 0.27f, 0.27f));
    mat4_t green = mat_from_trs(vec_make(0.645f, 0, -3.765f), vec_make(0, -2.04f, 0),
                                 vec_make(0.18f, 0.18f, 0.18f));
    uint64_t seen = test->renderer.planar.captures;
    test->pass.hybrid_reflections = false;
    if (scene_set_local(scene, test->quad.camera.node.slot, mat_identity()) != SCENE_OK ||
        scene_set_local(scene, test->quad.surface, mirror) != SCENE_OK ||
        scene_set_local(scene, test->card, mat_mul(red, pivot)) != SCENE_OK ||
        scene_set_local(scene, test->clipped, mat_mul(green, pivot)) != SCENE_OK ||
        scene_set_material(scene, test->card, PLANAR_RED) != SCENE_OK ||
        !planar_sample(test, 1, seen + 1))
        return false;
    test->pass.hybrid_reflections = true;
    if (!planar_sample(test, 0, seen + 2))
        return false;
    test->pass.width_px /= GPU_HALF_SIZE_DIVISOR;
    test->pass.height_px /= GPU_HALF_SIZE_DIVISOR;
    test->pass.force_rgba8 = false;
    test->pass.samples = 4;
    scene_material_t blended = PLANAR_BLUE;
    blended.blend = SCENE_BLENDED;
    blended.opacity = 1;
    if (scene_set_material(scene, test->quad.surface, blended) != SCENE_OK)
        return false;
    return planar_sample(test, 0, seen + 3) &&
           test->renderer.planar.snapshot.width_px == test->pass.width_px &&
           test->renderer.planar.snapshot.height_px == test->pass.height_px &&
           test->renderer.planar.snapshot.floating == test->renderer.scene_target.floating;
}

static bool planar_foreground(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    mat4_t block = mat_from_trs(vec_make(0.5f, 0, -2.2f), vec_zero(),
                                vec_make(0.1f, 0.1f, 0.1f));
    return scene_set_local(scene, test->card, block) == SCENE_OK &&
           scene_set_visible(scene, test->clipped, false) == SCENE_OK &&
           planar_sample(test, GPU_RGB, test->renderer.planar.captures + 1);
}

static bool planar_offscreen(planar_test_t *test)
{
    scene_t *scene = &test->quad.scene;
    mat4_t pivot = mat_translate(vec_make(0, 0, 3));
    mat4_t start = mat_translate(vec_make(0, 0, -3));
    mat4_t mirror = mat_mul(start, mat_mul(mat_rotate_y(1), pivot));
    mat4_t edge = mat_from_trs(vec_make(4.8f, 0, -5.1f), vec_zero(),
                               vec_make(0.2f, 0.2f, 0.2f));
    int32_t right = test->pass.width_px * (test->pass.height_px / 2 + 1) - 1;
    return scene_set_local(scene, test->quad.surface, mirror) == SCENE_OK &&
           scene_set_local(scene, test->card, edge) == SCENE_OK &&
           planar_sample(test, GPU_RGB, test->renderer.planar.captures + 1) &&
           test->frame->pixels[right][0] > 245;
}

static bool planar_repeat(planar_test_t *test, gpu_frame_t *previous)
{
    /* Both cards sit behind the eye. Only their reflection reaches the screen. */
    scene_detail_t row = {
        .repeat = {.count = 2, .step_m = {-6, 0, 0}, .excursion_m = {-5, 0, 0},
                   .speed_rad_s = 1}
    };
    scene_t *scene = &test->quad.scene;
    uint64_t first = test->renderer.planar.captures + 1;
    test->pass.time_s = 0;
    if (scene_set_detail(scene, test->card, &row) != SCENE_OK ||
        !planar_sample(test, 0, first) || !planar_sample(test, 0, first))
        return false;
    memcpy(previous, test->frame, sizeof(*previous));
    test->pass.time_s = MAT_PI / 2;
    if (!planar_sample(test, 0, first + 1) ||
        !memcmp(previous, test->frame, sizeof(*previous)))
        return false;
    memcpy(previous, test->frame, sizeof(*previous));
    ++test->surface.revision;
    return planar_sample(test, 0, first + 2) &&
           !memcmp(previous, test->frame, sizeof(*previous)) &&
           scene_set_detail(scene, test->card, NULL) == SCENE_OK;
}

static bool planar_commands(planar_test_t *test, game_t *game)
{
    scene_t *scene = &test->quad.scene;
    /* Points on the mirror have identical projections in both views. Place a
     * green card 1 m in front of it so overwriting the main projection moves it. */
    size_t card = NN_NONE;
    mat4_t pose = mat_from_trs(vec_make(0.5f, 0, -1.625f), vec_zero(),
                               vec_make(0.125f, 0.125f, 0.125f));
    if (scene_add(scene, &card, NN_NONE) != SCENE_OK ||
        scene_set_drawable(scene, card, test->quad.mesh, game->white) != SCENE_OK ||
        scene_set_local(scene, card, pose) != SCENE_OK ||
        scene_set_material(scene, card, PLANAR_GREEN) != SCENE_OK)
        return false;
    test->surface.preset = PLANAR_ULTRA;
    uint64_t seen = test->renderer.planar.captures;
    if (!planar_sample(test, 0, seen + 1) || test->frame->pixels[PLANAR_CENTER + 46][1] < 250)
        return false;
    game->baseline = *test->frame;
    test->pass.commands = &test->commands;
    return planar_sample(test, 0, seen + 2) &&
           !memcmp(&game->baseline, test->frame, sizeof(game->baseline)) &&
           planar_sample(test, 0, seen + 3) && test->commands.replays == 1 &&
           !memcmp(&game->baseline, test->frame, sizeof(game->baseline)) &&
           scene_remove(scene, card) == SCENE_OK;
}
