/* bar.c: bend two adjoining red strips over a white shadow receiver. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/gltf_gpu.h"
#include "nn3d/mesh_gpu.h"

enum {
    BAR_JOINTS = 2,
    BAR_VERTICES = 8,
    BAR_INDICES = 12,
    BAR_HALF = 4,
    BAR_MIN_PIXELS = 20,
    BAR_THRESHOLD = 16,
    BAR_HZ = 60
};

static const light_t BAR_LAMP = {
    .position = {0, 1, 1}, .color = {1, 0, 0}, .intensity = 1, .range_m = 3
};
static const float BAR_BEND_RAD = 1.570796327f;
static const float BAR_OFFSCREEN_M = 64.0f;
static const float BAR_SHADOW_DISTANCE_M = 12.0f;
/* Enlarge the tapered strip so its short shadow is measurable at 320 x 180. */
static const vec3_t BAR_STRIP_SCALE = {.x = 1.5f, .y = 1.5f, .z = 1.5f};
static const vec3_t BAR_EYE = {.y = 3, .z = 5};
static const vec3_t BAR_LOOK = {.y = -2, .z = -5};
static const vec3_t BAR_FLOOR_ORIGIN = {.y = -2};
static const vec3_t BAR_FLOOR_SIZE = {.x = 12, .y = 1, .z = 12};
static const scene_material_t BAR_RED = {.tint = {.x = 1}};
static const scene_material_t BAR_CUTOUT = {
    .tint = {.x = 1}, .blend = SCENE_CUTOUT, .cutoff = 0.5f
};
static const camera_cfg_t BAR_CAMERA = {
    .lens = {.fov_y_rad = 0.9f, .near_m = 0.1f, .far_m = 50},
    .chase = {.min_length_m = 1, .terrain_samples = 1}
};
static const render_env_t BAR_ENV = {
    .light_dir = {1, -1, -0.5f}, .ambient = 0.2f, .clear_color = {0.1f, 0.2f, 0.4f},
    .sun_color = {.x = 1, .y = 1, .z = 1}, .sun_intensity = 0.8f,
    .exposure = 1, .tone = RENDER_TONE_NONE,
    .shadow = {.radius_m = 8, .bias = 0.0001f, .strength = 0.9f, .cache_revision = 1}
};

/* Generate two independent copies so the rigid comparison uses the original upload. */
static bool bar_upload(mesh_t *rigid, mesh_t *skinned);

/* Reuse the harness block on a fresh graph and override its original texture. */
static bool bar_add_floor(const game_t *game, scene_t *scene);

/* Set up a free camera, white floor and red bar. */
static bool bar_build_scene(game_t *game, scene_t *scene, camera_t *camera, size_t *bar);

/* Build a two-joint bind pose or rotated palette around the shared edge. */
static bool bar_build_pose(mat4_t *palette, float radians);

/* Capture a single pass into scratch storage. */
static bool bar_capture(game_t *game, const render_pass_t *pass, gpu_frame_t *out);

/* Compare the two silhouettes separately from shadows on unchanged white geometry. */
static bool bar_compare_frames(const gpu_frame_t *straight, const gpu_frame_t *bent);

/* Reject duplicate, stale, short or oversized palettes before any draw. */
static bool bar_check_limits(renderer_t *renderer, render_pass_t pass, render_skin_t skin);

/* Move an offscreen object's vertices back into view, then drop its palette. */
static bool bar_check_bounds(game_t *game, scene_t *scene, render_pass_t pass, mat4_t *palette);

/* Verify a lamp outside the bind bound can illuminate the posed bar. */
static bool bar_check_local(game_t *game, render_pass_t pass);

/* Only the posed bar overlaps the fitted slices. Its shadow must reach the receiver. */
static bool bar_check_fitted_shadow(game_t *game, render_pass_t pass);

/* Compare the rigid, bind and bent poses on a prepared scene. */
static bool bar_check(game_t *game, scene_t *scene, mesh_t rigid, mesh_t skinned);

/* Retain the imported mesh until the final animated draw. */
static bool bar_import(game_t *game, scene_t *scene);

/* Play one second of the sample on the same shadow receiver as the generated bar. */
static bool bar_play(game_t *game, scene_t *scene, const gltf_asset_t *asset,
                     const gltf_gpu_t *gpu);

/* Build both palettes and compare the deformed silhouettes. */
static bool bar_draw_frames(game_t *game, const render_pass_t *pass, const anim_clip_t *clip,
                            mat4_t *matrices);

gpu_status_t gpu_check_bar(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    scene_t *scene = calloc(1, sizeof(*scene));
    if (scene == NULL)
        return GPU_ERR_ALLOC;
    mesh_t rigid = mesh_empty();
    mesh_t skinned = mesh_empty();
    bool passed = bar_upload(&rigid, &skinned);
    if (passed)
        passed = bar_check(game, scene, rigid, skinned);
    if (passed)
        passed = gpu_check_crowd(game, scene, skinned);
    mesh_deinit(&skinned);
    mesh_deinit(&rigid);
    printf("%s two-joint bar, palette capacity %zu\n", passed ? "PASS" : "FAIL",
           game->renderer.max_skin_joints);
    if (passed)
        passed = bar_import(game, scene);
    free(scene);
    return passed ? GPU_OK : GPU_ERR_PICTURE;
}

static bool bar_upload(mesh_t *rigid, mesh_t *skinned)
{
    assert(rigid && skinned);
    mesh_vertex_t vertices[BAR_VERTICES] = {
        {.px = -0.15f, .py = 0, .nz = 1}, {.px = 0.15f, .py = 0, .nz = 1},
        {.px = 0.15f, .py = 1, .nz = 1}, {.px = -0.15f, .py = 1, .nz = 1},
        {.px = -0.15f, .py = 1, .nz = 1}, {.px = 0.15f, .py = 1, .nz = 1},
        {.px = 0.15f, .py = 2, .nz = 1}, {.px = -0.15f, .py = 2, .nz = 1}
    };
    uint32_t indices[BAR_INDICES] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    anim_weights_t weights[BAR_VERTICES] = {0};
    for (size_t i = 0; i < BAR_VERTICES; i++) {
        uint16_t joint = (uint16_t)(i / BAR_HALF);
        weights[i] = (anim_weights_t){.joints = {joint, joint}, .weights = {1, 3}};
    }
    mesh_cpu_t cpu = {
        .vertices = vertices, .indices = indices,
        .vertex_count = BAR_VERTICES, .index_count = BAR_INDICES
    };
    if (mesh_upload(rigid, &cpu) != MESH_OK)
        return false;
    return mesh_upload_skin(skinned, &cpu, weights, BAR_JOINTS) == MESH_OK;
}

static bool bar_add_floor(const game_t *game, scene_t *scene)
{
    assert(game && scene && scene->count == 0);
    size_t slots = 0;
    gltf_placement_t place = {.parent = NN_NONE, .gpu = game->block_gpu};
    if (gltf_scene_add(scene, &slots, game->block, place) != GLTF_OK)
        return false;
    if (slots != 1)
        return false;
    scene_material_t white = {.tint = {.x = 1, .y = 1, .z = 1}};
    mesh_t mesh = scene->nodes[0].mesh;
    if (scene_set_drawable(scene, 0, mesh, game->white) != SCENE_OK)
        return false;
    if (scene_set_material(scene, 0, white) != SCENE_OK)
        return false;
    if (scene_set_position(scene, 0, BAR_FLOOR_ORIGIN) != SCENE_OK)
        return false;
    return scene_set_scale(scene, 0, BAR_FLOOR_SIZE) == SCENE_OK;
}

static bool bar_build_scene(game_t *game, scene_t *scene, camera_t *camera, size_t *bar)
{
    assert(game && scene && camera && bar);
    size_t eye = NN_NONE;
    vec3_t look = camera_euler_from_forward(BAR_LOOK);
    if (scene_init(scene) != SCENE_OK)
        return false;
    if (!bar_add_floor(game, scene))
        return false;
    if (camera_init(camera, BAR_CAMERA) != CAMERA_OK)
        return false;
    if (scene_add(scene, &eye, NN_NONE) != SCENE_OK)
        return false;
    if (scene_capture_ref(scene, &camera->node, eye) != SCENE_OK)
        return false;
    if (scene_set_position(scene, eye, BAR_EYE) != SCENE_OK)
        return false;
    if (scene_set_euler(scene, eye, look) != SCENE_OK)
        return false;
    if (scene_add(scene, bar, NN_NONE) != SCENE_OK)
        return false;
    if (scene_set_material(scene, *bar, BAR_RED) != SCENE_OK)
        return false;
    scene_update(scene);
    return true;
}

static bool bar_build_pose(mat4_t *palette, float radians)
{
    assert(palette);
    anim_local_t base = {.rotation = quat_identity(), .scale = {1, 1, 1}};
    anim_joint_t joints[BAR_JOINTS] = {
        {.parent = NN_NONE, .rest = base, .inverse_bind = mat_identity()},
        {.parent = 0, .rest = base, .inverse_bind = mat_translate(vec_make(0, -1, 0))}
    };
    joints[1].rest.position.y = 1;
    anim_skeleton_t skeleton = {0};
    if (anim_skeleton_init(&skeleton, joints, BAR_JOINTS) != ANIM_OK)
        return false;
    anim_local_t pose[] = {joints[0].rest, joints[1].rest};
    pose[1].rotation = quat_from_euler(vec_make(0, 0, radians));
    mat4_t model[BAR_JOINTS] = {0};
    anim_palette_t output = {.model = model, .skin = palette, .capacity = BAR_JOINTS};
    return anim_build_palette(skeleton, output, pose) == ANIM_OK;
}

static bool bar_capture(game_t *game, const render_pass_t *pass, gpu_frame_t *out)
{
    assert(game && pass && out);
    if (render_draw(&game->renderer, pass) != RENDER_OK)
        return false;
    return render_read_rgba(out->pixels[0], GPU_WIDTH, GPU_HEIGHT) == RENDER_OK;
}

static bool bar_compare_frames(const gpu_frame_t *straight, const gpu_frame_t *bent)
{
    assert(straight && bent);
    size_t silhouette = 0;
    size_t lost = 0;
    size_t gained = 0;
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        const uint8_t *a = straight->pixels[i];
        const uint8_t *b = bent->pixels[i];
        bool before = a[0] > a[1] + BAR_THRESHOLD;
        bool after = b[0] > b[1] + BAR_THRESHOLD;
        silhouette += before != after;
        if (a[0] != a[1] || b[0] != b[1])
            continue;
        gained += a[0] > b[0] + BAR_THRESHOLD;
        lost += b[0] > a[0] + BAR_THRESHOLD;
    }
    printf("Bar silhouette %zu, changed shadow pixels +%zu -%zu\n", silhouette, gained, lost);
    return silhouette > BAR_MIN_PIXELS && gained > BAR_MIN_PIXELS && lost > BAR_MIN_PIXELS;
}

static bool bar_check_limits(renderer_t *renderer, render_pass_t pass, render_skin_t skin)
{
    assert(renderer && pass.skin_count == 1);
    render_skin_t duplicate[] = {skin, skin};
    pass.skins = duplicate;
    pass.skin_count = 2;
    if (render_draw(renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.skin_count = 1;
    pass.skins = &skin;
    skin.count = renderer->max_skin_joints + 1;
    if (render_draw(renderer, &pass) != RENDER_ERR_LIMIT)
        return false;
    skin.count = 1;
    if (render_draw(renderer, &pass) != RENDER_ERR_ARG)
        return false;
    skin.count = BAR_JOINTS;
    skin.node.generation = 0;
    return render_draw(renderer, &pass) == RENDER_ERR_ARG;
}

static bool bar_check_bounds(game_t *game, scene_t *scene, render_pass_t pass, mat4_t *palette)
{
    assert(game && scene && pass.skins && palette);
    size_t node = NN_NONE;
    scene_status_t resolved = scene_resolve_ref(scene, &node, pass.skins[0].node);
    if (resolved != SCENE_OK)
        return false;
    vec3_t offset = vec_make(BAR_OFFSCREEN_M, 0, 0);
    scene_status_t moved = scene_set_position(scene, node, offset);
    if (moved != SCENE_OK)
        return false;
    scene_update(scene);
    for (size_t i = 0; i < BAR_JOINTS; i++)
        palette[i] = mat_translate(vec_make(-BAR_OFFSCREEN_M, 0, 0));
    if (!bar_check_local(game, pass) || !bar_check_fitted_shadow(game, pass))
        return false;
    if (scene_set_material(scene, node, BAR_CUTOUT) != SCENE_OK)
        return false;
    if (!bar_check_fitted_shadow(game, pass))
        return false;
    pass.env.shadow.strength = 0;
    render_status_t drawn = render_draw(&game->renderer, &pass);
    if (drawn != RENDER_OK)
        return false;
    uint64_t draws = game->renderer.stats.draw_calls;
    pass.skins = NULL;
    pass.skin_count = 0;
    drawn = render_draw(&game->renderer, &pass);
    if (drawn != RENDER_OK || game->renderer.stats.draw_calls + 1 != draws)
        return false;
    printf("PASS opaque and cutout skinned shadows and rigid culling without a palette\n");
    return true;
}

static bool bar_check_local(game_t *game, render_pass_t pass)
{
    assert(game && pass.skin_count == 1);
    pass.env.shadow.strength = 0;
    if (!bar_capture(game, &pass, &game->baseline))
        return false;
    pass.local_lights = (light_list_t){.lights = &BAR_LAMP, .count = 1};
    if (!bar_capture(game, &pass, &game->candidate))
        return false;
    size_t brightened = 0;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        const uint8_t *old = game->baseline.pixels[i];
        const uint8_t *lit = game->candidate.pixels[i];
        if (old[0] > BAR_THRESHOLD && old[1] <= 1 && old[2] <= 1 &&
            lit[0] > old[0] + BAR_THRESHOLD)
            brightened++;
    }
    printf("Posed bar local-light pixels %zu\n", brightened);
    return brightened > BAR_MIN_PIXELS;
}

static bool bar_check_fitted_shadow(game_t *game, render_pass_t pass)
{
    assert(game && pass.skins && pass.skin_count == 1);
    pass.env.shadow.cascades = SHADOW_MIN_CASCADES;
    pass.env.shadow.distance_m = BAR_SHADOW_DISTANCE_M;
    bool captured = bar_capture(game, &pass, &game->candidate);
    if (!captured)
        return false;
    uint64_t posed = game->renderer.stats.draw_calls;
    pass.skins = NULL;
    pass.skin_count = 0;
    captured = bar_capture(game, &pass, &game->baseline);
    if (!captured)
        return false;
    uint64_t rigid = game->renderer.stats.draw_calls;
    /* Count darkened white floor pixels only. The red silhouette cannot pass. */
    size_t shadow = 0;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        const uint8_t *lit = game->baseline.pixels[i];
        const uint8_t *cast = game->candidate.pixels[i];
        if (lit[0] == lit[1] && cast[0] == cast[1] && lit[0] > cast[0] + BAR_THRESHOLD)
            ++shadow;
    }
    /* One colour draw plus one caster per slice. The rigid bar misses all three. */
    bool submitted = posed == rigid + 1 + pass.env.shadow.cascades;
    printf("Fitted skinned bar shadow pixels %zu\n", shadow);
    return submitted && shadow > BAR_MIN_PIXELS;
}

static bool bar_check(game_t *game, scene_t *scene, mesh_t rigid, mesh_t skinned)
{
    assert(game && scene);
    size_t node = NN_NONE;
    camera_t camera = {0};
    mat4_t palette[BAR_JOINTS] = {0};
    render_skin_t skin = {.matrices = palette, .count = BAR_JOINTS};
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .env = BAR_ENV,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT
    };
    if (!bar_build_scene(game, scene, &camera, &node))
        return false;
    if (scene_set_drawable(scene, node, rigid, game->white) != SCENE_OK)
        return false;
    if (!bar_capture(game, &pass, &game->baseline))
        return false;
    if (scene_set_drawable(scene, node, skinned, game->white) != SCENE_OK)
        return false;
    if (scene_capture_ref(scene, &skin.node, node) != SCENE_OK)
        return false;
    if (!bar_build_pose(palette, 0))
        return false;
    pass.skins = &skin;
    pass.skin_count = 1;
    if (!bar_check_limits(&game->renderer, pass, skin))
        return false;
    if (!bar_capture(game, &pass, &game->candidate))
        return false;
    if (memcmp(&game->candidate, &game->baseline, sizeof(game->baseline)) != 0)
        return false;
    printf("PASS bind pose equals rigid draw\n");
    if (!bar_build_pose(palette, BAR_BEND_RAD))
        return false;
    if (!bar_capture(game, &pass, &game->candidate))
        return false;
    if (!bar_compare_frames(&game->baseline, &game->candidate))
        return false;
    return bar_check_bounds(game, scene, pass, palette);
}

static bool bar_import(game_t *game, scene_t *scene)
{
    assert(game && scene);
    char path[PATH_BYTES] = {0};
    gltf_asset_t *asset = NULL;
    gltf_gpu_t *gpu = NULL;
    const char *sample = "assets/SimpleSkin/SimpleSkin.gltf";
    bool passed = gpu_asset_path(path, sizeof(path), sample) == GPU_OK;
    if (passed)
        passed = gltf_asset_create(&asset, path) == GLTF_OK;
    if (passed)
        passed = gltf_gpu_create(&gpu, asset) == GLTF_OK;
    if (passed)
        passed = bar_play(game, scene, asset, gpu);
    gltf_gpu_destroy(gpu);
    gltf_asset_destroy(asset);
    printf("%s animated SimpleSkin, %d fixed ticks\n", passed ? "PASS" : "FAIL", BAR_HZ);
    return passed;
}

static bool bar_play(game_t *game, scene_t *scene, const gltf_asset_t *asset,
                     const gltf_gpu_t *gpu)
{
    assert(game && scene && asset && gpu);
    size_t anchor = NN_NONE;
    camera_t camera = {0};
    const anim_clip_t *clip = gltf_asset_clip(asset, 0);
    if (!clip || clip->skeleton.count != BAR_JOINTS)
        return false;
    if (!bar_build_scene(game, scene, &camera, &anchor))
        return false;
    mat4_t matrices[BAR_JOINTS] = {0};
    render_skin_t skin = {.matrices = matrices, .count = BAR_JOINTS};
    gltf_placement_t place = {
        .parent = anchor, .gpu = gpu, .skin_nodes = &skin.node, .skin_capacity = 1
    };
    size_t needed = 0;
    size_t node = NN_NONE;
    if (scene_set_scale(scene, anchor, BAR_STRIP_SCALE) != SCENE_OK)
        return false;
    if (gltf_scene_add(scene, &needed, asset, place) != GLTF_OK)
        return false;
    if (scene_resolve_ref(scene, &node, skin.node) != SCENE_OK)
        return false;
    if (scene_set_material(scene, node, BAR_RED) != SCENE_OK)
        return false;
    scene_update(scene);
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .env = BAR_ENV, .skins = &skin, .skin_count = 1,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT
    };
    return bar_draw_frames(game, &pass, clip, matrices);
}

static bool bar_draw_frames(game_t *game, const render_pass_t *pass, const anim_clip_t *clip,
                            mat4_t *matrices)
{
    assert(game && pass && clip && matrices);
    anim_player_t player = {.clip = clip, .loop = true};
    anim_local_t pose[BAR_JOINTS] = {0};
    anim_pose_t out = {.items = pose, .count = BAR_JOINTS};
    mat4_t model[BAR_JOINTS] = {0};
    anim_palette_t palette = {.model = model, .skin = matrices, .capacity = BAR_JOINTS};
    if (anim_sample(clip, out, 0, true) != ANIM_OK)
        return false;
    if (anim_build_palette(clip->skeleton, palette, pose) != ANIM_OK)
        return false;
    if (!bar_capture(game, pass, &game->baseline))
        return false;
    for (size_t i = 0; i < BAR_HZ; ++i) {
        if (anim_step(&player, out, NULL, 1.0 / (double)BAR_HZ) != ANIM_OK)
            return false;
    }
    if (anim_build_palette(clip->skeleton, palette, pose) != ANIM_OK)
        return false;
    if (!bar_capture(game, pass, &game->candidate))
        return false;
    return bar_compare_frames(&game->baseline, &game->candidate);
}
