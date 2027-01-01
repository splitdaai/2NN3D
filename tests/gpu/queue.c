/* queue.c: submission counters and readback checks on a separate, disposable scene. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/meshlets.h"
#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum {
    GPU_QUEUE_DRAWS = 20,
    GPU_QUEUE_CENTRE = (GPU_HEIGHT / 2) * GPU_WIDTH + GPU_WIDTH / 2,
    GPU_QUEUE_WALL_DARK = GPU_QUEUE_CENTRE + 58,
    GPU_QUEUE_WALL_LIT = GPU_QUEUE_CENTRE + 91,
    GPU_QUEUE_WALL_UPPER = GPU_QUEUE_CENTRE + 14 * GPU_WIDTH + 48,
    GPU_QUEUE_WALL_SHIFTED = GPU_QUEUE_CENTRE + 21 * GPU_WIDTH + 10,
    GPU_QUEUE_LAMP = GPU_QUEUE_CENTRE + 20 * GPU_WIDTH - 103,
    GPU_QUEUE_UPPER_LEFT = GPU_QUEUE_CENTRE + 20 * GPU_WIDTH - 30,
    GPU_QUEUE_LOWER_LEFT = GPU_QUEUE_CENTRE - 35 * GPU_WIDTH - 30,
    GPU_QUEUE_MIRROR_EDGE = GPU_QUEUE_CENTRE + 9 * GPU_WIDTH,
    GPU_QUEUE_MIRROR_BASE = GPU_QUEUE_CENTRE - 13 * GPU_WIDTH,
    GPU_QUEUE_RECEIVER_GAP_X = 264,
    GPU_QUEUE_RECEIVER_BOARD_X = 304,
    GPU_QUEUE_UPPER_SHADOW = 164 * GPU_WIDTH + 284
};

static const float GPU_QUEUE_OUTSIDE_M = 64;
static const float GPU_QUEUE_LIGHT_STEPS = 100.0f;
static const float GPU_QUEUE_WIND_M = 0.4f;
static const float GPU_QUEUE_PHASE_S = 2;
static const scene_material_t GPU_QUEUE_RED = {.tint = {1, 0, 0}, .opacity = 0.5f};
static const scene_material_t GPU_QUEUE_BLUE = {.tint = {0, 0, 1}, .opacity = 0.5f};

/* The two slots remain in insertion order, independent of their depths or materials. */
typedef struct {
    size_t a;
    size_t b;
} gpu_queue_pair_t;

/* Upload a quad or its single-joint upper half. The caller owns the resulting mesh. */
static bool gpu_queue_quad(mesh_t *out, bool upper);

/* Compare one quad with two pieces in the borrowed camera and shadow fixture. */
static bool gpu_queue_parts(game_t *game, render_pass_t pass, scene_t *scene,
                            const size_t *nodes);

/* Draw two triangles at one transform, restoring the shared quad before release. */
static bool gpu_queue_split(game_t *game, render_pass_t pass, scene_t *scene,
                            const size_t *nodes);

/* Pose the second triangle, then mask the first and restore its original material. */
static bool gpu_queue_states(game_t *game, render_pass_t pass, scene_t *scene,
                             const size_t *nodes);

/* Test per-caster culling for two coincident nodes borrowed from the queue fixture. */
static bool gpu_queue_bounds(game_t *game, render_pass_t pass, scene_t *scene,
                             gpu_queue_pair_t pair);

/* The back quad is entirely behind one triangle. A single colour submission suffices. */
static bool gpu_queue_occlusion(game_t *game, render_pass_t pass, scene_t *scene,
                                gpu_queue_pair_t pair);

/* At half resolution, compare both pixels and draw counts with occlusion disabled. */
static bool gpu_queue_half_scale(game_t *game, render_pass_t pass, uint64_t draws);

/* Scaled and jittered views must retain both quads even with an occluder. */
static bool gpu_queue_retains_pair(renderer_t *renderer, const render_pass_t *pass);

/* Runs the checks with borrowed GPU handles. The caller releases them even on failure. */
static gpu_status_t gpu_queue_run(game_t *game, scene_t *scene, mesh_t quad, texture_t other);

/* Rewind a procedural row and compare the moving copy and its shadow to explicit quads. */
static bool gpu_queue_row(game_t *game, scene_t *scene, mesh_t quad);

/* Add two small quads casting onto a larger background receiver. */
static bool gpu_queue_row_place(scene_t *scene, size_t *nodes, mesh_t quad, texture_t white);

/* Reset the supplied scene and attach its only camera at the origin. */
static bool gpu_queue_camera(scene_t *scene, camera_t *camera);

/* Verify exact pixels with two disjoint visible intervals in the borrowed empty scene. */
static gpu_status_t gpu_queue_meshlets(game_t *game, scene_t *scene);

/* Compare whole and selected submissions in the required temporary scene. */
static gpu_status_t gpu_queue_ranges(game_t *game, scene_t *scene, mesh_t full, mesh_t parts);

/* Check the borrowed alternating batch for draw, binding or inspection failures. */
static gpu_status_t gpu_queue_batch(game_t *game, const render_pass_t *pass);

/* Verify inspection marks a projected node without changing the next uninspected frame. */
static bool gpu_queue_inspect(game_t *game, const render_pass_t *pass);

/* Compare ordinary submission with both recording and replay in the same target. */
static bool gpu_queue_commands(game_t *game, render_pass_t pass);

/* Check the triangle fallback, resident quad and bend in actual framebuffer pixels. */
static bool gpu_queue_foliage(game_t *game, render_pass_t pass, scene_t *scene,
                              gpu_queue_pair_t pair);

/* Sample static, loaded and windy frames using the borrowed single-quad cache. */
static bool gpu_queue_motion(game_t *game, render_pass_t pass, mesh_cache_t *cache, mesh_t quad);

/* Compare reflected pixels around a rooted card beyond the main camera. */
static bool gpu_queue_mirror(game_t *game, render_pass_t pass, scene_t *scene,
                             gpu_queue_pair_t pair);

/* Require both roots to stay bright and the upper edge to move right or left. */
static bool gpu_queue_edges(game_t *game, render_pass_t pass, bool left, bool right);

/* Borrow the live fixture for the cutout check. Release its temporary texture on all paths. */
static gpu_status_t gpu_queue_detail(game_t *game, render_pass_t pass, scene_t *scene,
                                     gpu_queue_pair_t pair);

/* Verify the live scene uses the coarse triangle in both passes of the required fixture. */
static gpu_status_t gpu_queue_mask(game_t *game, render_pass_t pass, scene_t *scene,
                                   gpu_queue_pair_t pair);

/* Check the stripe on the required triangle through a cutout to opaque round trip. */
static bool gpu_queue_toggle(game_t *game, render_pass_t pass, scene_t *scene, size_t node);

/* Sample a lit gap beside the board's cast shadow on a second quad in the live scene. */
static gpu_status_t gpu_queue_shadow(game_t *game, render_pass_t pass, scene_t *scene,
                                     size_t receiver);

/* Verify fixed culling and shadow removal, then preserve a cached near tile. */
static gpu_status_t gpu_queue_cache(game_t *game, render_pass_t pass, scene_t *scene,
                                    gpu_queue_pair_t pair);

/* Compare the textured cutout and its shadow to the general program's saved frame. */
static bool gpu_queue_variant(game_t *game, render_pass_t pass);

/* Check both the savings and the exact pixels after updating just the far tile. */
static gpu_status_t gpu_queue_tile(game_t *game, render_pass_t pass, scene_t *scene,
                                   gpu_queue_pair_t pair);

/* Sweep an opaque shadow across the cutout, then remove its caster entirely. */
static gpu_status_t gpu_queue_regions(game_t *game, render_pass_t pass, scene_t *scene,
                                      gpu_queue_pair_t pair);

/* Check the gap, stationary board and full readback. Preserve the new revision. */
static bool gpu_queue_region_frame(game_t *game, render_pass_t *pass, bool gap_lit);

/* Captures the test view without involving the golden fixture. */
static bool gpu_queue_frame(renderer_t *renderer, render_pass_t pass, gpu_frame_t *out);

/* Hide one slot of the live scene. Return true if the required fixture reads identical pixels. */
static bool gpu_queue_is_occluded(game_t *game, scene_t *scene, render_pass_t pass, size_t node);

/* At equal depth, descending GL names must not change the live scene's compositing order. */
static bool gpu_queue_tie(game_t *game, scene_t *scene, render_pass_t pass, gpu_queue_pair_t pair);

/* Set half-opacity red over blue in the required scene. Returns false on a bad slot. */
static bool gpu_queue_colours(scene_t *scene, size_t red, size_t blue);

/* True when the required pixel shows the specified primary over the other at half opacity. */
static bool gpu_queue_is_composite(const uint8_t *pixel, size_t top);

/* Place a red quad in front of a blue one, preserving the requested insertion order. */
static bool gpu_queue_place(scene_t *scene, size_t front, size_t back);

/* Swaps the two insertion slots, then verifies opaque depth rejection at every pixel. */
static bool gpu_queue_blend(game_t *game, scene_t *scene, render_pass_t pass,
                            gpu_queue_pair_t pair);

gpu_status_t gpu_check_queue(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    char path[PATH_BYTES] = {0};
    texture_t other = {0};
    mesh_t quad = {0};
    gpu_status_t asset = gpu_asset_path(path, sizeof(path), "assets/white.ppm");
    if (asset != GPU_OK)
        return asset;
    texture_status_t loaded = texture_load_2d(&other, path, TEXTURE_SRGB);
    if (loaded != TEXTURE_OK)
        return GPU_ERR_ASSET;
    scene_t *scene = calloc(1, sizeof(*scene));
    gpu_status_t status = scene ? GPU_ERR_RENDER : GPU_ERR_ALLOC;
    if (scene && gpu_queue_quad(&quad, false))
        status = gpu_queue_run(game, scene, quad, other);
    if (status == GPU_OK && !gpu_queue_row(game, scene, quad))
        status = GPU_ERR_PICTURE;
    if (status == GPU_OK)
        status = gpu_queue_meshlets(game, scene);
    if (status == GPU_OK)
        status = gpu_check_depth(game);
    free(scene);
    mesh_deinit(&quad);
    texture_deinit(&other);
    printf("%s render queue\n", status == GPU_OK ? "PASS" : "FAIL");
    return status;
}

static bool gpu_queue_quad(mesh_t *out, bool upper)
{
    assert(out);
    mesh_vertex_t vertices[] = {
        {.px = -1, .py = -1, .nz = 1}, {.px = 1, .py = -1, .nz = 1, .u = 1},
        {.px = 1, .py = 1, .nz = 1, .u = 1, .v = 1}, {.px = -1, .py = 1, .nz = 1, .v = 1}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    mesh_cpu_t cpu = {.vertices = vertices, .indices = upper ? indices + 3 : indices,
                      .vertex_count = 4, .index_count = upper ? 3 : 6};
    if (upper) {
        anim_weights_t weights[4] = {0};
        for (size_t i = 0; i < cpu.vertex_count; ++i)
            weights[i].weights[0] = 1;
        return mesh_upload_skin(out, &cpu, weights, 1) == MESH_OK;
    }
    return mesh_upload(out, &cpu) == MESH_OK;
}

static bool gpu_queue_row_place(scene_t *scene, size_t *nodes, mesh_t quad, texture_t white)
{
    static const vec3_t centres[] = {{-1.5f, -0.5f, -3}, {0, 0.5f, -3}, {0, 0, -5}};
    static const vec3_t scales[] = {{0.5f, 0.5f, 1}, {0.5f, 0.5f, 1}, {5, 3, 1}};
    assert(scene && nodes);
    for (size_t i = 0; i < sizeof(centres) / sizeof(centres[0]); ++i) {
        scene_material_t material = {.tint = {1, 1, 1}, .no_shadow = i == 2};
        if (i < 2) {
            material.blend = SCENE_CUTOUT;
            material.cutoff = 0.5f;
            material.tint = vec_make(1, 0, 0);
        }
        if (scene_add(scene, &nodes[i], NN_NONE) != SCENE_OK ||
            scene_set_drawable(scene, nodes[i], quad, white) != SCENE_OK ||
            scene_set_material(scene, nodes[i], material) != SCENE_OK ||
            scene_set_position(scene, nodes[i], centres[i]) != SCENE_OK ||
            scene_set_scale(scene, nodes[i], scales[i]) != SCENE_OK)
            return false;
    }
    scene_update(scene);
    return true;
}

static bool gpu_queue_row(game_t *game, scene_t *scene, mesh_t quad)
{
    static const scene_detail_t row = {
        .repeat = {.step_m = {3, 0, 0}, .excursion_m = {0, 2, 0},
                   .speed_rad_s = 1.57079633f, .count = 2}
    };
    assert(game && scene);
    size_t nodes[3] = {0};
    camera_t camera = {0};
    if (!gpu_queue_camera(scene, &camera) || !gpu_queue_row_place(scene, nodes, quad, game->white))
        return false;
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {1.5f, 0, -1}, .sun_color = {1, 1, 1}, .sun_intensity = 1,
                .exposure = 1, .tone = RENDER_TONE_NONE,
                .shadow = {.radius_m = 12, .strength = 1, .cache_revision = 1}}
    };
    renderer_t *renderer = &game->renderer;
    if (!gpu_queue_frame(renderer, pass, &game->baseline) ||
        scene_set_visible(scene, nodes[1], false) != SCENE_OK ||
        scene_set_detail(scene, nodes[0], &row) != SCENE_OK)
        return false;
    scene_update(scene);
    /* At one second the copy reaches the reference y. Its shadow is at x=3, z=-5. */
    size_t shadow = 106 * GPU_WIDTH + 259;
    pass.time_s = 1;
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) ||
        game->candidate.pixels[shadow][0] != 0 || renderer->stats.stream_bytes != 0 ||
        renderer->stats.instances_drawn != 4 || renderer->stats.draw_calls != GPU_OUTPUT_DRAWS + 3)
        return false;
    pass.time_s = 0;
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        game->candidate.pixels[shadow][0] < 100)
        return false;
    pass.time_s = 1;
    return gpu_queue_frame(renderer, pass, &game->candidate) &&
           memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
}

static bool gpu_queue_camera(scene_t *scene, camera_t *camera)
{
    assert(scene && camera);
    camera_cfg_t cfg = {.lens = {.fov_y_rad = 1, .near_m = 0.1f, .far_m = 50},
                        .chase = {.min_length_m = 1, .terrain_samples = 1}};
    size_t eye = NN_NONE;
    return scene_init(scene) == SCENE_OK && scene_add(scene, &eye, NN_NONE) == SCENE_OK &&
           camera_init(camera, cfg) == CAMERA_OK &&
           scene_capture_ref(scene, &camera->node, eye) == SCENE_OK;
}

static gpu_status_t gpu_queue_run(game_t *game, scene_t *scene, mesh_t quad, texture_t other)
{
    assert(game && scene);
    camera_t camera = {0};
    if (!gpu_queue_camera(scene, &camera))
        return GPU_ERR_SCENE;
    size_t nodes[GPU_QUEUE_DRAWS] = {0};
    for (size_t i = 0; i < GPU_QUEUE_DRAWS; i++) {
        texture_t texture = i % 2 ? other : game->white;
        if (scene_add(scene, &nodes[i], NN_NONE) != SCENE_OK ||
            scene_set_drawable(scene, nodes[i], quad, texture) != SCENE_OK ||
            scene_set_position(scene, nodes[i], vec_make(0, 0, -4)) != SCENE_OK)
            return GPU_ERR_SCENE;
    }
    scene_update(scene);
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.ambient = 1, .light_dir = {0, 0, -1}, .exposure = 1, .tone = RENDER_TONE_NONE}
    };
    gpu_status_t batch = gpu_queue_batch(game, &pass);
    if (batch != GPU_OK)
        return batch;
    for (size_t i = 2; i < GPU_QUEUE_DRAWS; i++) {
        if (scene_set_visible(scene, nodes[i], false) != SCENE_OK)
            return GPU_ERR_SCENE;
    }
    gpu_queue_pair_t pair = {.a = nodes[0], .b = nodes[1]};
    if (!gpu_queue_commands(game, pass) || !gpu_queue_parts(game, pass, scene, nodes) ||
        !gpu_queue_occlusion(game, pass, scene, pair) ||
        !gpu_queue_foliage(game, pass, scene, pair) ||
        !gpu_queue_mirror(game, pass, scene, pair))
        return GPU_ERR_PICTURE;
    bool tied = gpu_queue_tie(game, scene, pass, pair);
    if (!tied)
        return GPU_ERR_PICTURE;
    bool blended = gpu_queue_blend(game, scene, pass, pair);
    if (!blended)
        return GPU_ERR_PICTURE;
    return gpu_queue_detail(game, pass, scene, pair);
}

static gpu_status_t gpu_queue_batch(game_t *game, const render_pass_t *pass)
{
    assert(game && pass);
    renderer_t *renderer = &game->renderer;
    /* Warm the scene target so its allocation never counts as an albedo bind. */
    render_status_t drawn = render_draw(renderer, pass);
    if (drawn == RENDER_OK)
        drawn = render_draw(renderer, pass);
    if (drawn != RENDER_OK)
        return GPU_ERR_RENDER;
    const perf_render_t *stats = &renderer->stats;
    if (stats->draw_calls < GPU_OUTPUT_DRAWS || stats->texture_binds < GPU_OUTPUT_BINDS)
        return GPU_ERR_PICTURE;
    uint64_t draws = stats->draw_calls - GPU_OUTPUT_DRAWS;
    uint64_t binds = stats->texture_binds - GPU_OUTPUT_BINDS;
    printf("Alternating textures: %" PRIu64 " draws, %" PRIu64 " binds\n", draws, binds);
    /* The mesh pass also binds the fallback cubemap once. */
    if (draws != GPU_QUEUE_DRAWS || binds != 3)
        return GPU_ERR_PICTURE;
    return gpu_queue_inspect(game, pass) ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_queue_inspect(game_t *game, const render_pass_t *pass)
{
    enum { PANEL_PIXEL = 12 * GPU_WIDTH + GPU_WIDTH - 18 };
    assert(game && pass);
    renderer_t *renderer = &game->renderer;
    inspector_t sample = {0};
    gpu_frame_t *before = &game->baseline;
    gpu_frame_t *after = &game->candidate;
    uint64_t draws = renderer->stats.draw_calls;
    if (render_read_rgba((uint8_t *)before->pixels, GPU_WIDTH, GPU_HEIGHT) != RENDER_OK ||
        render_draw_inspector(renderer, &sample, pass, INSPECTOR_STAY) != RENDER_OK ||
        render_read_rgba((uint8_t *)after->pixels, GPU_WIDTH, GPU_HEIGHT) != RENDER_OK)
        return false;
    if (!sample.colour || !renderer->stats.hud_draws || renderer->stats.draw_calls != draws)
        return false;
    if (!memcmp(before->pixels[GPU_QUEUE_CENTRE], after->pixels[GPU_QUEUE_CENTRE], GPU_RGB) ||
        !memcmp(before->pixels[PANEL_PIXEL], after->pixels[PANEL_PIXEL], GPU_RGB))
        return false;
    return gpu_queue_frame(renderer, *pass, after) && !memcmp(before, after, sizeof(*before));
}

static bool gpu_queue_parts(game_t *game, render_pass_t pass, scene_t *scene,
                            const size_t *nodes)
{
    assert(game && nodes && scene && nodes[2] < scene->count);
    gpu_queue_pair_t pair = {.a = nodes[0], .b = nodes[1]};
    size_t receiver = nodes[2];
    /* The angled light shifts the quad's shadow two metres to the right on the rear wall. */
    pass.env.ambient = 0;
    pass.env.light_dir = vec_make(1, 0, -1);
    pass.env.sun_color = vec_make(1, 1, 1);
    pass.env.sun_intensity = 1;
    pass.env.shadow = (shadow_cfg_t){
        .strength = 1, .cascades = SHADOW_MIN_CASCADES, .distance_m = 12,
        .size_px = SHADOW_DEFAULT_SIZE / 2
    };
    scene_material_t wall = {.tint = {1, 1, 1}, .no_shadow = true};
    if (scene_set_visible(scene, pair.b, false) != SCENE_OK ||
        scene_set_material(scene, receiver, wall) != SCENE_OK ||
        scene_set_visible(scene, receiver, true) != SCENE_OK ||
        scene_set_scale(scene, receiver, vec_make(2, 2, 1)) != SCENE_OK ||
        scene_set_position(scene, receiver, vec_make(2, 0, -6)) != SCENE_OK)
        return false;
    scene_update(scene);
    if (!gpu_queue_frame(&game->renderer, pass, &game->baseline))
        return false;
    uint8_t dark = game->baseline.pixels[GPU_QUEUE_WALL_DARK][0];
    uint8_t lit = game->baseline.pixels[GPU_QUEUE_WALL_LIT][0];
    printf("Shared model shadow and light %u %u\n", (unsigned)dark, (unsigned)lit);
    return dark == 0 && lit > 100 && gpu_queue_split(game, pass, scene, nodes) &&
           gpu_queue_bounds(game, pass, scene, pair);
}

static bool gpu_queue_split(game_t *game, render_pass_t pass, scene_t *scene,
                            const size_t *nodes)
{
    assert(game && nodes && scene && nodes[2] < scene->count);
    size_t first = nodes[0];
    size_t second = nodes[1];
    mesh_t quad = scene->nodes[first].mesh;
    texture_t other = scene->nodes[second].texture;
    mesh_t lower = quad;
    lower.index_count = MESH_TRIANGLE_CORNERS;
    mesh_t upper = {0};
    if (!gpu_queue_quad(&upper, true))
        return false;
    renderer_t *renderer = &game->renderer;
    uint64_t whole = renderer->stats.draw_calls;
    bool ok = scene_set_drawable(scene, first, lower, game->white) == SCENE_OK &&
              scene_set_drawable(scene, second, upper, game->white) == SCENE_OK &&
              gpu_queue_frame(renderer, pass, &game->candidate);
    /* One more camera draw and one more draw per tile, with every pixel preserved. */
    ok = ok && renderer->stats.draw_calls == whole + 1 + SHADOW_MIN_CASCADES &&
         !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
    /* Three distinct textures keep the lower half, upper half and wall in that order. */
    const uint8_t clear[] = {255, 255, 255, 0};
    texture_rgba8_t image = {
        .pixels = clear, .bytes = sizeof(clear), .width_px = 1, .height_px = 1
    };
    texture_t texture = {0};
    ok = ok && texture_upload_rgba(&texture, image, TEXTURE_SRGB) == TEXTURE_OK &&
         scene_set_drawable(scene, first, lower, texture) == SCENE_OK &&
         scene_set_drawable(scene, second, upper, other) == SCENE_OK &&
         gpu_queue_states(game, pass, scene, nodes);
    bool restored = scene_set_drawable(scene, first, quad, game->white) == SCENE_OK &&
                    scene_set_drawable(scene, second, quad, other) == SCENE_OK &&
                    scene_set_visible(scene, nodes[2], false) == SCENE_OK;
    texture_deinit(&texture);
    mesh_deinit(&upper);
    return ok && restored;
}

static bool gpu_queue_states(game_t *game, render_pass_t pass, scene_t *scene,
                             const size_t *nodes)
{
    assert(game && scene && nodes && nodes[1] < scene->count);
    /* Moving the top half two metres left extends only its bound to the red lamp.
     * On the green wall its shadow must leave the original triangle and follow it. */
    static const light_t lamp = {
        .position = {-2.5f, 0.5f, -3.5f}, .color = {1, 0, 0}, .intensity = 1, .range_m = 0.75f
    };
    mat4_t pose = mat_translate(vec_make(-2, 0, 0));
    render_skin_t skin = {.matrices = &pose, .count = 1};
    pass.skins = &skin;
    pass.skin_count = 1;
    pass.env.sun_color = vec_make(0, 1, 0);
    pass.local_lights = (light_list_t){.lights = &lamp, .count = 1};
    gpu_frame_t *frame = &game->candidate;
    if (scene_capture_ref(scene, &skin.node, nodes[1]) != SCENE_OK ||
        !gpu_queue_frame(&game->renderer, pass, frame) ||
        frame->pixels[GPU_QUEUE_LAMP][0] < 100 ||
        frame->pixels[GPU_QUEUE_WALL_UPPER][1] < 100 ||
        frame->pixels[GPU_QUEUE_WALL_SHIFTED][1] != 0 ||
        frame->pixels[GPU_QUEUE_WALL_DARK][1] != 0)
        return false;

    /* The lower triangle now discards every fragment. The opaque upper triangle
     * returns to its bind pose and must cast a shadow without testing alpha. */
    pass.skins = NULL;
    pass.skin_count = 0;
    scene_material_t mask = {.tint = {1, 1, 1}, .blend = SCENE_CUTOUT, .cutoff = 0.5f};
    scene_material_t original = scene->nodes[nodes[0]].material;
    bool ok = scene_set_material(scene, nodes[0], mask) == SCENE_OK &&
              gpu_queue_frame(&game->renderer, pass, frame) &&
              frame->pixels[GPU_QUEUE_WALL_UPPER][1] == 0 &&
              frame->pixels[GPU_QUEUE_WALL_SHIFTED][1] > 100 &&
              frame->pixels[GPU_QUEUE_WALL_DARK][1] > 100;
    return scene_set_material(scene, nodes[0], original) == SCENE_OK && ok;
}

static bool gpu_queue_bounds(game_t *game, render_pass_t pass, scene_t *scene,
                             gpu_queue_pair_t pair)
{
    assert(game && scene && pair.a < pair.b && pair.b < scene->count);
    mesh_t quad = scene->nodes[pair.a].mesh;
    mesh_t wide = quad;
    wide.radius_m = 2 * GPU_QUEUE_OUTSIDE_M;
    vec3_t centre = mat_translation(scene->nodes[pair.a].local);
    vec3_t outside = vec_make(GPU_QUEUE_OUTSIDE_M, 0, centre.z);
    if (scene_set_drawable(scene, pair.a, wide, game->white) != SCENE_OK ||
        scene_set_position(scene, pair.a, outside) != SCENE_OK ||
        scene_set_position(scene, pair.b, outside) != SCENE_OK)
        return false;
    scene_update(scene);
    renderer_t *renderer = &game->renderer;
    if (!gpu_queue_frame(renderer, pass, &game->candidate))
        return false;
    /* Both are casters. Only the first bound spans the camera and both shadow tiles.
     * Reusing its clip matrix must not admit the second, tightly bounded quad. */
    const draw_queue_t *queue = &renderer->queue;
    if (queue->count != 2 || queue->entries[0].node != pair.a || !queue->entries[1].caster ||
        renderer->stats.draw_calls != 1 + SHADOW_MIN_CASCADES + GPU_OUTPUT_DRAWS)
        return false;
    if (scene_set_drawable(scene, pair.a, quad, game->white) != SCENE_OK ||
        scene_set_position(scene, pair.a, centre) != SCENE_OK ||
        scene_set_position(scene, pair.b, centre) != SCENE_OK)
        return false;
    scene_update(scene);
    return true;
}

static bool gpu_queue_commands(game_t *game, render_pass_t pass)
{
    assert(game && !pass.commands);
    renderer_t *renderer = &game->renderer;
    if (!gpu_queue_frame(renderer, pass, &game->baseline) ||
        !game->baseline.pixels[GPU_QUEUE_CENTRE][0])
        return false;
    pass.commands = calloc(1, sizeof(*pass.commands));
    if (!pass.commands)
        return false;
    bool match = gpu_queue_frame(renderer, pass, &game->candidate) &&
                 !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) &&
                 gpu_queue_frame(renderer, pass, &game->candidate) &&
                 !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) &&
                 pass.commands->replays == 1;
    free(pass.commands);
    return match;
}

static bool gpu_queue_foliage(game_t *game, render_pass_t pass, scene_t *scene,
                              gpu_queue_pair_t pair)
{
    assert(game && scene && pair.b < scene->count);
    mesh_t quad = scene->nodes[pair.b].mesh;
    texture_t texture = scene->nodes[pair.b].texture;
    mesh_t triangle = quad;
    triangle.index_count = MESH_TRIANGLE_CORNERS;
    mesh_slot_t slot = {0};
    mesh_cache_t cache = {0};
    size_t bytes = 4 * sizeof(mesh_vertex_t) + 6 * sizeof(uint32_t);
    scene_detail_t foliage = {
        .cache = &cache, .count = 1, .radius_m = quad.radius_m, .max_error_px = 1,
        .levels = {{.slot = 0, .error_m = 1}}, .wind_root_m = -1, .wind_response = 1
    };
    if (mesh_cache_init(&cache, &slot, 1, bytes) != MESH_OK ||
        scene_set_visible(scene, pair.a, false) != SCENE_OK ||
        scene_set_drawable(scene, pair.b, triangle, texture) != SCENE_OK ||
        scene_set_detail(scene, pair.b, &foliage) != SCENE_OK)
        return false;
    bool motion = gpu_queue_motion(game, pass, &cache, quad);
    bool cleared = scene_set_detail(scene, pair.b, NULL) == SCENE_OK &&
                   scene_set_drawable(scene, pair.b, quad, texture) == SCENE_OK &&
                   scene_set_visible(scene, pair.a, true) == SCENE_OK;
    return motion && cleared;
}

static bool gpu_queue_motion(game_t *game, render_pass_t pass, mesh_cache_t *cache, mesh_t quad)
{
    assert(game && cache);
    renderer_t *renderer = &game->renderer;
    /* At z = -4 the static quad spans roughly 41 pixels on each side of centre.
     * Its first triangle misses the upper left. Wind moves that edge past our
     * sample, but the bottom edge of the same quad stays nearly stationary. */
    bool missing = gpu_queue_frame(renderer, pass, &game->baseline) &&
                   !game->baseline.pixels[GPU_QUEUE_UPPER_LEFT][0];
    bool full = mesh_cache_admit(cache, 0, quad, cache->budget_bytes) == MESH_OK &&
                gpu_queue_frame(renderer, pass, &game->candidate) &&
                game->candidate.pixels[GPU_QUEUE_UPPER_LEFT][0] == 255;
    pass.env.wind_dir.x = 1;
    pass.env.wind_strength_m = GPU_QUEUE_WIND_M;
    pass.env.wind_time_s = GPU_QUEUE_PHASE_S;
    bool bent = gpu_queue_frame(renderer, pass, &game->candidate) &&
                !game->candidate.pixels[GPU_QUEUE_UPPER_LEFT][0] &&
                game->candidate.pixels[GPU_QUEUE_LOWER_LEFT][0] == 255;
    pass.env.wind_strength_m = 0;
    bool restored = mesh_cache_evict(cache, 0).vao == quad.vao &&
                    gpu_queue_frame(renderer, pass, &game->candidate) &&
                    !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
    printf("Resident foliage fallback=%d loaded=%d motion=%d evicted=%d\n",
           missing, full, bent, restored);
    return missing && full && bent && restored;
}

static bool gpu_queue_mirror(game_t *game, render_pass_t pass, scene_t *scene,
                             gpu_queue_pair_t pair)
{
    assert(game && scene);
    vec3_t original = mat_translation(scene->nodes[pair.b].local);
    planar_surface_t surface = {.normal = {0, 0, 1}, .strength = 1};
    if (scene_capture_ref(scene, &surface.node, pair.a) != SCENE_OK ||
        scene_set_material(scene, pair.a, GPU_QUEUE_BLUE) != SCENE_OK ||
        scene_set_material(scene, pair.b, GPU_QUEUE_RED) != SCENE_OK ||
        scene_set_position(scene, pair.b, vec_make(0, 0, 2)) != SCENE_OK ||
        scene_set_euler(scene, pair.b, vec_make(0, MAT_PI, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.planar = &surface;
    pass.env.wind_dir.x = 1;
    pass.env.wind_strength_m = GPU_QUEUE_WIND_M;
    scene_detail_t reed = {.wind_root_m = -1, .wind_response = 1};
    if (!gpu_queue_edges(game, pass, true, true) ||
        scene_set_detail(scene, pair.b, &reed) != SCENE_OK)
        return false;
    /* The first change affects only the submitted transform. It must invalidate
     * the mirror even when the clock, scene pose and resource names are fixed. */
    uint64_t saved = game->renderer.planar.captures;
    bool bent = gpu_queue_edges(game, pass, false, true) &&
                gpu_queue_edges(game, pass, false, true) &&
                game->renderer.planar.captures == saved + 1;
    pass.env.wind_time_s = 1.4f;
    bool reversed = gpu_queue_edges(game, pass, true, false) &&
                    game->renderer.planar.captures == saved + 2;
    if (scene_set_detail(scene, pair.b, NULL) != SCENE_OK ||
        scene_set_euler(scene, pair.b, vec_zero()) != SCENE_OK ||
        scene_set_position(scene, pair.b, original) != SCENE_OK)
        return false;
    scene_update(scene);
    return bent && reversed;
}

static bool gpu_queue_edges(game_t *game, render_pass_t pass, bool left, bool right)
{
    assert(game && pass.planar);
    if (!gpu_queue_frame(&game->renderer, pass, &game->candidate))
        return false;
    /* The reflected card spans about 33 px at ten metres. Its upper edge shifts
     * ten pixels at this row while the base samples move less than two pixels. */
    const gpu_frame_t *frame = &game->candidate;
    return frame->pixels[GPU_QUEUE_MIRROR_BASE - 10][0] > 250 &&
           frame->pixels[GPU_QUEUE_MIRROR_BASE + 10][0] > 250 &&
           (frame->pixels[GPU_QUEUE_MIRROR_EDGE - 10][0] > 250) == left &&
           (frame->pixels[GPU_QUEUE_MIRROR_EDGE + 10][0] > 250) == right;
}

static gpu_status_t gpu_queue_detail(game_t *game, render_pass_t pass, scene_t *scene,
                                     gpu_queue_pair_t pair)
{
    assert(game && scene);
    assert(pair.b < scene->count);
    mesh_t quad = scene->nodes[pair.b].mesh;
    texture_t original = scene->nodes[pair.b].texture;
    /* Borrow the existing VAO. Only the lower right triangle survives at this level. */
    mesh_t first = quad;
    first.index_count = 3;
    scene_detail_t detail = {.count = 1, .levels = {{.mesh = first, .below_px = 1000}}};
    scene_material_t mask = {.tint = {1, 1, 1}, .blend = SCENE_CUTOUT, .cutoff = 0.5f};
    const uint8_t stripe[] = {255, 255, 255, 0, 255, 255, 255, 255};
    texture_t texture = {0};
    texture_rgba8_t image = {
        .pixels = stripe, .bytes = sizeof(stripe), .width_px = 2, .height_px = 1
    };
    texture_status_t loaded = texture_upload_rgba(&texture, image, TEXTURE_SRGB);
    if (loaded != TEXTURE_OK)
        return GPU_ERR_ASSET;
    scene_status_t setup = scene_set_drawable(scene, pair.b, quad, texture);
    if (setup == SCENE_OK)
        setup = scene_set_material(scene, pair.b, mask);
    if (setup == SCENE_OK)
        setup = scene_set_detail(scene, pair.b, &detail);
    gpu_status_t status = GPU_ERR_SCENE;
    if (setup == SCENE_OK)
        status = gpu_queue_mask(game, pass, scene, pair);
    scene_status_t cleared = scene_set_detail(scene, pair.b, NULL);
    scene_status_t restored = scene_set_drawable(scene, pair.b, quad, original);
    texture_deinit(&texture);
    if (cleared != SCENE_OK || restored != SCENE_OK)
        return GPU_ERR_SCENE;
    return status;
}

static gpu_status_t gpu_queue_mask(game_t *game, render_pass_t pass, scene_t *scene,
                                   gpu_queue_pair_t pair)
{
    assert(game && scene);
    assert(pair.a != pair.b);
    renderer_t *renderer = &game->renderer;
    pass.env.shadow = (shadow_cfg_t){.radius_m = 12, .strength = 1};
    bool drawn = gpu_queue_frame(renderer, pass, &game->candidate);
    if (!drawn)
        return GPU_ERR_RENDER;
    /* Sample on either side of the stripe, below the triangle's diagonal. */
    size_t row = (GPU_HEIGHT / 6) * GPU_WIDTH + GPU_WIDTH / 2;
    uint8_t gap = game->candidate.pixels[row - GPU_WIDTH / 8][0];
    uint8_t board = game->candidate.pixels[row + GPU_WIDTH / 8][0];
    bool shared = renderer->stats.triangles == 2 + GPU_OUTPUT_TRIANGLES &&
                  renderer->stats.draw_calls == 2 + GPU_OUTPUT_DRAWS;
    printf("Cutout gap and board: %u %u\n", (unsigned)gap, (unsigned)board);
    if (!shared || gap != 0 || board != 255 || !gpu_queue_toggle(game, pass, scene, pair.b))
        return GPU_ERR_PICTURE;
    /* At z = -4 this light shifts the mask three metres to the right. */
    pass.env.light_dir = vec_make(1.5f, 0, -1);
    pass.env.shadow.cache_revision = 1;
    pass.env.ambient = 0;
    pass.env.sun_color = vec_make(1, 1, 1);
    pass.env.sun_intensity = 1;
    return gpu_queue_cache(game, pass, scene, pair);
}

static gpu_status_t gpu_queue_cache(game_t *game, render_pass_t pass, scene_t *scene,
                                    gpu_queue_pair_t pair)
{
    renderer_t *renderer = &game->renderer;
    gpu_status_t fixed = gpu_queue_shadow(game, pass, scene, pair.a);
    if (fixed != GPU_OK)
        return fixed;
    game->baseline = game->candidate;
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        renderer->stats.draw_calls != 2 + GPU_OUTPUT_DRAWS ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return GPU_ERR_PICTURE;
    if (!gpu_queue_variant(game, pass))
        return GPU_ERR_PICTURE;
    /* Push the mask behind the camera and beyond both fitted near planes.
     * Moving along the light ray must preserve both the gap and its shadow. */
    vec3_t mask = mat_translation(scene->nodes[pair.b].world);
    vec3_t shift = vec_scale(pass.env.light_dir, GPU_QUEUE_LIGHT_STEPS);
    scene_status_t moved = scene_set_position(scene, pair.b, vec_sub(mask, shift));
    if (moved != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    size_t board = (GPU_HEIGHT / 3) * GPU_WIDTH + GPU_QUEUE_RECEIVER_BOARD_X;
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        renderer->stats.draw_calls != 1 + GPU_OUTPUT_DRAWS ||
        game->candidate.pixels[board][0] <= 100)
        return GPU_ERR_PICTURE;
    pass.env.shadow.cascades = SHADOW_MIN_CASCADES;
    pass.env.shadow.distance_m = pass.env.shadow.radius_m;
    pass.env.shadow.size_px = SHADOW_DEFAULT_SIZE / 2;
    gpu_status_t fitted = gpu_queue_shadow(game, pass, scene, pair.a);
    if (fitted != GPU_OK)
        return fitted;
    uint64_t expected = 1 + SHADOW_MIN_CASCADES + GPU_OUTPUT_DRAWS;
    if (renderer->stats.draw_calls != expected)
        return GPU_ERR_PICTURE;
    return gpu_queue_tile(game, pass, scene, pair);
}

static bool gpu_queue_variant(game_t *game, render_pass_t pass)
{
    renderer_t *renderer = &game->renderer;
    pass.specialize_materials = true;
    return gpu_queue_frame(renderer, pass, &game->candidate) && renderer->mesh_program &&
           renderer->mesh_program == renderer->lambert.mesh.shader.program &&
           memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
}

static gpu_status_t gpu_queue_tile(game_t *game, render_pass_t pass, scene_t *scene,
                                   gpu_queue_pair_t pair)
{
    renderer_t *renderer = &game->renderer;
    game->baseline = game->candidate;
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        renderer->stats.draw_calls != 1 + GPU_OUTPUT_DRAWS ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return GPU_ERR_PICTURE;
    /* Off camera, above the near tile but inside the far one. Updating the far
     * tile alone must leave the near tile's cutout shadow intact. */
    size_t extra = NN_NONE;
    const scene_node_t *mask = &scene->nodes[pair.b];
    if (scene_add(scene, &extra, NN_NONE) != SCENE_OK ||
        scene_set_drawable(scene, extra, mask->mesh, mask->texture) != SCENE_OK ||
        scene_set_position(scene, extra, vec_make(0, 10, -6)) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return GPU_ERR_PICTURE;
    uint64_t partial = renderer->stats.draw_calls;
    pass.env.shadow.cache_revision = 0;
    if (!gpu_queue_frame(renderer, pass, &game->candidate) ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return GPU_ERR_PICTURE;
    uint64_t full = renderer->stats.draw_calls;
    printf("Shadow tile refresh: %" PRIu64 " draws versus %" PRIu64 " full\n", partial, full);
    if (partial != 3 + GPU_OUTPUT_DRAWS || full != partial + 1)
        return GPU_ERR_PICTURE;
    /* Extend the receiver and reuse the far caster above the moving region.
     * Light shifts its shadow to (3, 1.8, -4), near pixel (284, 164). */
    if (scene_set_scale(scene, pair.a, vec_make(1, 2, 1)) != SCENE_OK ||
        scene_set_position(scene, extra, vec_make(0, 1.8f, -2)) != SCENE_OK ||
        scene_set_scale(scene, extra, vec_make(0.15f, 0.15f, 0.15f)) != SCENE_OK)
        return GPU_ERR_SCENE;
    return gpu_queue_regions(game, pass, scene, pair);
}

static gpu_status_t gpu_queue_regions(game_t *game, render_pass_t pass, scene_t *scene,
                                      gpu_queue_pair_t pair)
{
    assert(game && scene && pair.b < scene->count);
    pass.env.shadow = (shadow_cfg_t){
        .radius_m = 12, .strength = 1, .cache_revision = 1, .cache_regions = true, .filtered = true
    };
    /* At z = -1 the shadow shifts 4.5 m right. Cover the gap, then uncover it
     * without clearing the stationary triangle's shadow under the board. */
    size_t moving = NN_NONE;
    const scene_node_t *mask = &scene->nodes[pair.b];
    vec3_t cover = vec_make(-2.2f, 0, -1);
    if (scene_set_position(scene, pair.b, vec_make(0, 0, -2)) != SCENE_OK ||
        scene_add(scene, &moving, NN_NONE) != SCENE_OK ||
        scene_set_drawable(scene, moving, mask->mesh, mask->texture) != SCENE_OK ||
        scene_set_position(scene, moving, cover) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (!gpu_queue_frame(&game->renderer, pass, &game->candidate))
        return GPU_ERR_RENDER;
    if (scene_set_position(scene, moving, vec_make(-3.3f, 0, -1)) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (!gpu_queue_region_frame(game, &pass, true))
        return GPU_ERR_PICTURE;
    if (scene_set_position(scene, moving, cover) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (!gpu_queue_region_frame(game, &pass, false))
        return GPU_ERR_PICTURE;
    if (scene_set_visible(scene, moving, false) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (!gpu_queue_region_frame(game, &pass, true))
        return GPU_ERR_PICTURE;
    pass.env.shadow.strength = 0;
    return gpu_queue_frame(&game->renderer, pass, &game->candidate) &&
           game->candidate.pixels[GPU_QUEUE_UPPER_SHADOW][0] > 100 ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_queue_region_frame(game_t *game, render_pass_t *pass, bool gap_lit)
{
    assert(game && pass);
    renderer_t *renderer = &game->renderer;
    if (!gpu_queue_frame(renderer, *pass, &game->candidate) ||
        renderer->shadow_history.region_mask != 1)
        return false;
    render_shadow_region_t region = renderer->shadow_history.regions[0];
    int32_t width = region.right - region.left;
    int32_t height = region.top - region.bottom;
    size_t row = (GPU_HEIGHT / 3) * GPU_WIDTH;
    uint8_t gap = game->candidate.pixels[row + GPU_QUEUE_RECEIVER_GAP_X][0];
    uint8_t board = game->candidate.pixels[row + GPU_QUEUE_RECEIVER_BOARD_X][0];
    uint8_t upper = game->candidate.pixels[GPU_QUEUE_UPPER_SHADOW][0];
    uint64_t partial = renderer->stats.draw_calls;
    ++pass->env.shadow.cache_revision;
    if (!gpu_queue_frame(renderer, *pass, &game->baseline))
        return false;
    uint64_t full = renderer->stats.draw_calls;
    printf("Shadow region: %" PRId32 " x %" PRId32 " texels, %" PRIu64 " draws versus %"
           PRIu64 " full, gap %u board %u upper %u\n", width, height, partial, full,
           (unsigned)gap, (unsigned)board, (unsigned)upper);
    return width > 0 && width < SHADOW_DEFAULT_SIZE && height > 0 &&
           height < SHADOW_DEFAULT_SIZE && (gap_lit ? gap > 100 : gap == 0) && board == 0 &&
           upper == 0 && full == partial + 1 &&
           memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
}

static bool gpu_queue_toggle(game_t *game, render_pass_t pass, scene_t *scene, size_t node)
{
    assert(game && scene && node < scene->count);
    scene_material_t mask = scene->nodes[node].material;
    scene_material_t solid = mask;
    solid.blend = SCENE_OPAQUE;
    renderer_t *renderer = &game->renderer;
    if (scene_set_material(scene, node, solid) != SCENE_OK ||
        !gpu_queue_frame(renderer, pass, &game->baseline))
        return false;
    /* The texture stays fixed. Low-alpha texels must fill the gap only in the opaque draw. */
    size_t gap = (GPU_HEIGHT / 6) * GPU_WIDTH + GPU_WIDTH / 2 - GPU_WIDTH / 8;
    return game->baseline.pixels[gap][0] == 255 &&
           scene_set_material(scene, node, mask) == SCENE_OK &&
           gpu_queue_frame(renderer, pass, &game->baseline) &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static gpu_status_t gpu_queue_shadow(game_t *game, render_pass_t pass, scene_t *scene,
                                     size_t receiver)
{
    assert(game && scene);
    assert(receiver < scene->count);
    /* Both sample points are outside the source triangle's camera silhouette. */
    scene_material_t white = {.tint = {1, 1, 1}, .no_shadow = true};
    scene_status_t status = scene_set_material(scene, receiver, white);
    if (status == SCENE_OK)
        status = scene_set_position(scene, receiver, vec_make(3, 0, -4));
    if (status == SCENE_OK)
        status = scene_set_visible(scene, receiver, true);
    if (status != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    bool drawn = gpu_queue_frame(&game->renderer, pass, &game->candidate);
    if (!drawn)
        return GPU_ERR_RENDER;
    size_t row = (GPU_HEIGHT / 3) * GPU_WIDTH;
    uint8_t lit = game->candidate.pixels[row + GPU_QUEUE_RECEIVER_GAP_X][0];
    uint8_t dark = game->candidate.pixels[row + GPU_QUEUE_RECEIVER_BOARD_X][0];
    printf("Cutout receiver gap and shadow (%s): %u %u\n",
           pass.env.shadow.cascades ? "fitted" : "fixed", (unsigned)lit, (unsigned)dark);
    return lit > 100 && dark == 0 ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_queue_frame(renderer_t *renderer, render_pass_t pass, gpu_frame_t *out)
{
    assert(renderer && out);
    return render_draw(renderer, &pass) == RENDER_OK &&
           render_read_rgba((uint8_t *)out->pixels, GPU_WIDTH, GPU_HEIGHT) == RENDER_OK;
}

static bool gpu_queue_is_occluded(game_t *game, scene_t *scene, render_pass_t pass, size_t node)
{
    assert(game && scene);
    assert(node < scene->count);
    bool both = gpu_queue_frame(&game->renderer, pass, &game->candidate);
    if (!both)
        return false;
    scene_status_t hidden = scene_set_visible(scene, node, false);
    if (hidden != SCENE_OK)
        return false;
    bool single = gpu_queue_frame(&game->renderer, pass, &game->baseline);
    return single && memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
}

static bool gpu_queue_tie(game_t *game, scene_t *scene, render_pass_t pass, gpu_queue_pair_t pair)
{
    assert(game && scene);
    assert(pair.a < pair.b && pair.b < scene->count);
    texture_t x = scene->nodes[pair.a].texture;
    texture_t y = scene->nodes[pair.b].texture;
    mesh_t quad = scene->nodes[pair.a].mesh;
    bool descending = x.id > y.id;
    scene_status_t status = scene_set_drawable(scene, pair.a, quad, descending ? x : y);
    if (status == SCENE_OK)
        status = scene_set_drawable(scene, pair.b, quad, descending ? y : x);
    if (status == SCENE_OK)
        status = scene_set_material(scene, pair.a, GPU_QUEUE_RED);
    if (status == SCENE_OK)
        status = scene_set_material(scene, pair.b, GPU_QUEUE_BLUE);
    if (status != SCENE_OK)
        return false;
    bool hidden = gpu_queue_is_occluded(game, scene, pass, pair.a);
    const uint8_t *pixel = game->baseline.pixels[GPU_QUEUE_CENTRE];
    if (!hidden || pixel[2] != 255 || pixel[0] != 0)
        return false;
    status = scene_set_visible(scene, pair.a, true);
    if (status != SCENE_OK)
        return false;
    bool painted = gpu_queue_colours(scene, pair.a, pair.b);
    if (!painted)
        return false;
    bool drawn = gpu_queue_frame(&game->renderer, pass, &game->candidate);
    return drawn && gpu_queue_is_composite(game->candidate.pixels[GPU_QUEUE_CENTRE], 2);
}

static bool gpu_queue_colours(scene_t *scene, size_t red, size_t blue)
{
    assert(scene);
    assert(red != blue);
    scene_material_t first = GPU_QUEUE_RED;
    scene_material_t second = GPU_QUEUE_BLUE;
    first.blend = SCENE_BLENDED;
    second.blend = SCENE_BLENDED;
    scene_status_t status = scene_set_material(scene, red, first);
    if (status == SCENE_OK)
        status = scene_set_material(scene, blue, second);
    return status == SCENE_OK;
}

static bool gpu_queue_is_composite(const uint8_t *pixel, size_t top)
{
    assert(pixel);
    assert(top == 0 || top == 2);
    size_t back = top == 0 ? 2 : 0;
    printf("Blended centre: %u %u %u\n", (unsigned)pixel[0], (unsigned)pixel[1],
           (unsigned)pixel[2]);
    /* The output pass encodes linear 0.5 and 0.25 as dithered sRGB. */
    return pixel[top] >= 187 && pixel[top] <= 188 && pixel[1] == 0 &&
           pixel[back] >= 136 && pixel[back] <= 138;
}

static bool gpu_queue_place(scene_t *scene, size_t front, size_t back)
{
    assert(scene && front != back);
    bool painted = gpu_queue_colours(scene, front, back);
    if (!painted)
        return false;
    scene_status_t status = scene_set_position(scene, front, vec_make(0, 0, -2));
    if (status == SCENE_OK)
        status = scene_set_position(scene, back, vec_make(0, 0, -4));
    if (status != SCENE_OK)
        return false;
    scene_update(scene);
    return true;
}

static bool gpu_queue_blend(game_t *game, scene_t *scene, render_pass_t pass,
                            gpu_queue_pair_t pair)
{
    assert(game && scene);
    assert(pair.a < pair.b && pair.b < scene->count);
    bool ready = gpu_queue_place(scene, pair.a, pair.b);
    if (!ready)
        return false;
    bool drawn = gpu_queue_frame(&game->renderer, pass, &game->baseline);
    if (!drawn)
        return false;
    ready = gpu_queue_place(scene, pair.b, pair.a);
    if (!ready)
        return false;
    drawn = gpu_queue_frame(&game->renderer, pass, &game->candidate);
    if (!drawn || memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0)
        return false;
    const uint8_t *pixel = game->baseline.pixels[GPU_QUEUE_CENTRE];
    bool composite = gpu_queue_is_composite(pixel, 0);
    if (!composite)
        return false;
    scene_status_t opaque = scene_set_material(scene, pair.b, GPU_QUEUE_RED);
    if (opaque != SCENE_OK)
        return false;
    bool hidden = gpu_queue_is_occluded(game, scene, pass, pair.a);
    return hidden && pixel[0] == 255 && pixel[2] == 0;
}

static gpu_status_t gpu_queue_meshlets(game_t *game, scene_t *scene)
{
    assert(game && scene);
    enum { TRIANGLES = 3 * MESHLET_TRIANGLES + 1, CORNERS = TRIANGLES * MESH_TRIANGLE_CORNERS };
    mesh_vertex_t vertices[] = {
        {.px = 20, .py = -1, .nz = 1}, {.px = 22, .py = -1, .nz = 1}, {.px = 21, .py = 1, .nz = 1},
        {.px = -2, .py = -1, .nz = 1}, {.px = -1, .py = -1, .nz = 1}, {.px = -2, .py = 1, .nz = 1},
        {.px = -1, .py = -1, .nz = 1}, {.px = 1, .py = -1, .nz = 1}, {.py = 1, .nz = 1}
    };
    uint32_t indices[CORNERS] = {0};
    const uint32_t starts[] = {0, 3, 0, 6};
    for (uint32_t i = 0; i < CORNERS; i++) {
        indices[i] = starts[i / MESHLET_INDICES] + i % MESH_TRIANGLE_CORNERS;
    }
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = sizeof(vertices) / sizeof(vertices[0]),
                      .indices = indices, .index_count = CORNERS};
    mesh_t full = mesh_empty();
    mesh_t parts = mesh_empty();
    mesh_status_t status = mesh_upload(&full, &cpu);
    if (status != MESH_OK)
        return GPU_ERR_ASSET;
    status = mesh_upload_meshlets(&parts, &cpu, 2);
    gpu_status_t result = GPU_ERR_ASSET;
    if (status == MESH_OK)
        result = gpu_queue_ranges(game, scene, full, parts);
    mesh_deinit(&parts);
    mesh_deinit(&full);
    return result;
}

static gpu_status_t gpu_queue_ranges(game_t *game, scene_t *scene, mesh_t full, mesh_t parts)
{
    assert(game && scene);
    assert(mesh_is_live(full) && parts.meshlets);
    camera_t camera = {0};
    size_t node = NN_NONE;
    if (!gpu_queue_camera(scene, &camera) ||
        scene_add(scene, &node, NN_NONE) != SCENE_OK ||
        scene_set_position(scene, node, vec_make(0, 0, -4)) != SCENE_OK ||
        scene_set_drawable(scene, node, full, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.ambient = 1, .light_dir = {0, 0, -1}, .exposure = 1, .tone = RENDER_TONE_NONE}
    };
    scene_update(scene);
    if (gpu_read_pass(&game->renderer, &game->baseline, &pass) != GPU_OK)
        return GPU_ERR_RENDER;
    if (scene_set_drawable(scene, node, parts, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK)
        return GPU_ERR_RENDER;
    const perf_render_t *stats = &game->renderer.stats;
    if (game->candidate.pixels[GPU_QUEUE_CENTRE][0] != 255 ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) ||
        stats->triangles != MESHLET_TRIANGLES + 1 + GPU_OUTPUT_TRIANGLES ||
        stats->draw_calls != 2 + GPU_OUTPUT_DRAWS)
        return GPU_ERR_PICTURE;
    return GPU_OK;
}

static bool gpu_queue_occlusion(game_t *game, render_pass_t pass, scene_t *scene,
                                gpu_queue_pair_t pair)
{
    assert(game && scene);
    draw_occluder_t face = {
        .vao = scene->nodes[pair.a].mesh.vao, .triangle = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}}
    };
    if (scene_capture_ref(scene, &face.node, pair.a) != SCENE_OK ||
        scene_set_position(scene, pair.b, vec_make(1, -1, -10)) != SCENE_OK ||
        scene_set_scale(scene, pair.b, vec_make(0.25f, 0.25f, 0.25f)) != SCENE_OK ||
        scene_set_material(scene, pair.b, GPU_QUEUE_RED) != SCENE_OK)
        return false;
    scene_update(scene);
    if (!gpu_queue_frame(&game->renderer, pass, &game->baseline))
        return false;
    uint64_t draws = game->renderer.stats.draw_calls;
    pass.occluder = &face;
    if (!gpu_queue_frame(&game->renderer, pass, &game->candidate) ||
        game->renderer.stats.draw_calls + 1 != draws ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->candidate)))
        return false;
    if (!gpu_queue_half_scale(game, pass, draws))
        return false;
    /* Collection uses the unjittered display view. Its one-pixel guard only
     * applies at native resolution and without temporal offsets. */
    pass.scene_percent = 75;
    if (!gpu_queue_retains_pair(&game->renderer, &pass))
        return false;
    pass.scene_percent = 100;
    pass.temporal = true;
    if (!gpu_queue_retains_pair(&game->renderer, &pass))
        return false;
    if (scene_set_position(scene, pair.b, vec_make(0, 0, -4)) != SCENE_OK ||
        scene_set_scale(scene, pair.b, vec_make(1, 1, 1)) != SCENE_OK ||
        scene_set_material(scene, pair.b, scene_material_default()) != SCENE_OK)
        return false;
    scene_update(scene);
    printf("PASS hidden opaque quad saves one draw with identical pixels\n");
    return true;
}

static bool gpu_queue_retains_pair(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass && pass->occluder);
    const draw_queue_t *queue = &renderer->queue;
    return render_draw(renderer, pass) == RENDER_OK && queue->count == 2 &&
           queue->entries[0].visible && queue->entries[1].visible;
}

static bool gpu_queue_half_scale(game_t *game, render_pass_t pass, uint64_t draws)
{
    assert(game && pass.occluder);
    /* Downsampling changes the coverage guard. Draw both objects at the reduced scale. */
    pass.scene_percent = 50;
    if (!gpu_queue_frame(&game->renderer, pass, &game->candidate) ||
        game->renderer.stats.draw_calls != draws)
        return false;
    pass.occluder = NULL;
    if (!gpu_queue_frame(&game->renderer, pass, &game->baseline) ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->candidate)))
        return false;
    return true;
}
