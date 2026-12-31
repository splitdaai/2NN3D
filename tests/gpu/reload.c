/* Render a red ridge, reject malformed edits, then swap channels on a valid edit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/reload.h"

typedef struct {
    renderer_t renderer;
    scene_t scene;
    size_t ground;
    reload_t owner;
    char material[PATH_BYTES];
    char green[PATH_BYTES];
    char block[PATH_BYTES];
    char obj[PATH_BYTES];
    char copy[PATH_BYTES];
    char swap[PATH_BYTES];
    char wrong[PATH_BYTES];
} gpu_reload_t;

/* Check the initial set, individual feature selection and cache reuse. */
static bool gpu_preparation(renderer_t *renderer);

/* Reject incompatible samples before linking, then reuse the resolve without history. */
static bool gpu_prepare_temporal(renderer_t *renderer);

/* Prior preparation without specialization must leave both optional slots untouched.
 * Request both without a scene, then verify that repeating the request reuses each link. */
static bool gpu_prepare_variants(renderer_t *renderer);

/* Require both hybrid settings without supplying a scene, plane data or dimensions. */
static bool gpu_prepare_hybrid(renderer_t *renderer);

/* Set up isolated ownership and apply edits from the fixture assets. */
static bool gpu_edits(gpu_reload_t *test, game_t *game);

/* A failure in any file must leave the original resources usable. */
static bool gpu_reject(gpu_reload_t *test, game_t *game, reload_paths_t valid,
                       reload_paths_t replacement);

/* Load the current handles into the ground and count saturated pixels. */
static bool gpu_color(gpu_reload_t *test, game_t *game, size_t channel);

gpu_status_t gpu_check_reload(game_t *game)
{
    gpu_reload_t *test = calloc(1, sizeof(*test));
    if (!test)
        return GPU_ERR_ALLOC;
    bool ok = render_init(&test->renderer) == RENDER_OK &&
              gpu_preparation(&test->renderer) && gpu_prepare_variants(&test->renderer) &&
              gpu_prepare_hybrid(&test->renderer) && gpu_edits(test, game);
    reload_deinit(&test->owner);
    reload_deinit(&test->owner);
    render_deinit(&test->renderer);
    free(test);
    ok = ok && render_device_is_ok();
    printf("%s program warmup, rejected edits and live replacement\n", ok ? "PASS" : "FAIL");
    return ok ? GPU_OK : GPU_ERR_RENDER;
}

static bool gpu_preparation(renderer_t *r)
{
    if (!r->mesh.shader.program || !r->line.program || !r->output.shader.program ||
        r->lit_mesh.shader.program || r->day.program || r->sky.program || r->instances.vao ||
        r->masked_mesh.shader.program || r->cutout_shadow.program || r->fxaa.shader.program)
        return false;
    render_pass_t features = {.env = {.shadow = {.strength = 1}}};
    if (render_prepare(r, NULL) != RENDER_ERR_ARG || render_prepare(r, &features) != RENDER_OK ||
        !r->masked_mesh.shader.program || !r->cutout_shadow.program ||
        r->lit_mesh.shader.program || r->instances.vao)
        return false;
    uint32_t shadow = r->cutout_shadow.program;
    uint32_t masked = r->masked_mesh.shader.program;
    if (render_prepare(r, &features) != RENDER_OK || r->masked_mesh.shader.program != masked)
        return false;
    features.local_lights.count = 1;
    features.fxaa = true;
    if (render_prepare(r, &features) != RENDER_OK || !r->lit_mesh.shader.program ||
        !r->fxaa.shader.program || r->day.program || r->sky.program || r->instances.vao)
        return false;
    uint32_t local = r->lit_mesh.shader.program;
    daylight_t daylight = {0};
    skybox_t sky = {0};
    features.daylight = &daylight;
    features.sky = &sky;
    features.env.bloom_strength = 1;
    features.force_rgba8 = true;
    if (render_prepare(r, &features) != RENDER_OK || !r->day.program || r->sky.program ||
        r->cutout_shadow.program != shadow || r->lit_mesh.shader.program != local ||
        r->upsample.shader.program || r->downsample.shader.program)
        return false;
    features.daylight = NULL;
    features.force_rgba8 = false;
    features.batch_count = 1;
    return render_prepare(r, &features) == RENDER_OK && r->sky.program && r->instances.vao &&
           render_post_is_live(&r->upsample) == r->float_supported &&
           render_post_is_live(&r->downsample) == r->float_supported && !r->target_objects &&
           gpu_prepare_temporal(r);
}

static bool gpu_prepare_temporal(renderer_t *renderer)
{
    render_pass_t pass = {.temporal = true, .samples = RENDER_MSAA_2X};
    const render_post_t *resolve = &renderer->temporal.resolve;
    if (render_prepare(renderer, &pass) != RENDER_ERR_ARG || render_post_is_live(resolve))
        return false;
    pass.samples = 0;
    if (render_prepare(renderer, &pass) != RENDER_OK || !render_post_is_live(resolve))
        return false;
    uint32_t program = resolve->shader.program;
    return render_prepare(renderer, &pass) == RENDER_OK && resolve->shader.program == program &&
           !renderer->target_objects && !renderer->temporal.valid;
}

static bool gpu_prepare_variants(renderer_t *r)
{
    if (r->lambert.attempted || r->scalar_ggx.attempted ||
        r->lambert.mesh.shader.program || r->scalar_ggx.mesh.shader.program)
        return false;
    render_pass_t features = {.specialize_materials = true};
    if (render_prepare(r, &features) != RENDER_OK)
        return false;
    uint32_t lambert = r->lambert.mesh.shader.program;
    uint32_t scalar = r->scalar_ggx.mesh.shader.program;
    if (!lambert || !scalar || lambert == scalar)
        return false;
    return render_prepare(r, &features) == RENDER_OK && !r->target_objects &&
           r->lambert.mesh.shader.program == lambert && r->scalar_ggx.mesh.shader.program == scalar;
}

static bool gpu_prepare_hybrid(renderer_t *renderer)
{
    planar_surface_t plane = {0};
    render_pass_t features = {.planar = &plane};
    if (render_prepare(renderer, &features) != RENDER_OK || renderer->hybrid_mesh.shader.program)
        return false;
    features.planar = NULL;
    features.hybrid_reflections = true;
    if (render_prepare(renderer, &features) != RENDER_OK || renderer->hybrid_mesh.shader.program)
        return false;
    features.planar = &plane;
    if (render_prepare(renderer, &features) != RENDER_OK)
        return false;
    uint32_t program = renderer->hybrid_mesh.shader.program;
    return program && render_prepare(renderer, &features) == RENDER_OK &&
           renderer->hybrid_mesh.shader.program == program && !renderer->target_objects;
}

static bool gpu_edits(gpu_reload_t *test, game_t *game)
{
    if (gpu_asset_path(test->material, PATH_BYTES, "assets/red.material") != GPU_OK ||
        gpu_asset_path(test->green, PATH_BYTES, "assets/green.material") != GPU_OK ||
        gpu_asset_path(test->block, PATH_BYTES, "assets/block.obj") != GPU_OK ||
        gpu_asset_path(test->obj, PATH_BYTES, "assets/ridge.obj") != GPU_OK ||
        gpu_asset_path(test->copy, PATH_BYTES, "assets/copy.frag") != GPU_OK ||
        gpu_asset_path(test->swap, PATH_BYTES, "assets/swap.frag") != GPU_OK ||
        gpu_asset_path(test->wrong, PATH_BYTES, "assets/wrong.frag") != GPU_OK)
        return false;
    test->scene = game->scene;
    for (size_t i = 0; i < test->scene.count; ++i) {
        if (test->scene.nodes[i].mesh.vao == game->block_mesh.vao &&
            scene_set_visible(&test->scene, i, false) != SCENE_OK)
            return false;
    }
    reload_paths_t paths = {test->material, test->obj, test->copy};
    reload_paths_t replacement = {test->green, test->block, test->copy};
    if (scene_resolve_ref(&test->scene, &test->ground, game->ground) != SCENE_OK ||
        reload_files(&test->owner, paths) != RELOAD_OK || !gpu_color(test, game, 0))
        return false;
    game->baseline = game->candidate;
    if (!gpu_reject(test, game, paths, replacement))
        return false;
    paths.fragment = test->swap;
    if (reload_files(&test->owner, paths) != RELOAD_OK || !gpu_color(test, game, 2))
        return false;
    float radius = test->owner.mesh.radius_m;
    return reload_files(&test->owner, replacement) == RELOAD_OK &&
           test->owner.mesh.radius_m < radius && gpu_color(test, game, 1);
}

static bool gpu_reject(gpu_reload_t *test, game_t *game, reload_paths_t valid,
                       reload_paths_t replacement)
{
    reload_t *live = &test->owner;
    uint32_t vao = live->mesh.vao;
    uint32_t program = live->post.shader.program;
    reload_paths_t bad = valid;
    bad.material = valid.obj;
    if (reload_files(live, bad) != RELOAD_ERR_MATERIAL)
        return false;
    bad = valid;
    bad.obj = valid.material;
    if (reload_files(live, bad) != RELOAD_ERR_MESH)
        return false;
    bad = valid;
    fputs("Checking invalid GLSL. Expect a shader diagnostic.\n", stderr);
    bad.fragment = valid.material;
    if (reload_files(live, bad) != RELOAD_ERR_SHADER)
        return false;
    bad = replacement;
    bad.fragment = test->wrong;
    return reload_files(live, bad) == RELOAD_ERR_SHADER && live->mesh.vao == vao &&
           live->post.shader.program == program && gpu_color(test, game, 0) &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->candidate));
}

static bool gpu_color(gpu_reload_t *test, game_t *game, size_t channel)
{
    reload_t *live = &test->owner;
    if (scene_set_drawable(&test->scene, test->ground, live->mesh, game->white) != SCENE_OK ||
        scene_set_material(&test->scene, test->ground, live->material) != SCENE_OK)
        return false;
    render_pass_t pass = {
        .scene = &test->scene, .camera = &game->camera, .post = &live->post,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.ambient = 1, .exposure = 1, .tone = RENDER_TONE_NONE, .light_dir = {0, -1, 0}}
    };
    if (gpu_read_pass(&test->renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    size_t matched = 0;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        const uint8_t *pixel = game->candidate.pixels[i];
        if (pixel[channel] >= 250 && pixel[(channel + 1) % GPU_RGB] < 5 &&
            pixel[(channel + 2) % GPU_RGB] < 5)
            matched++;
    }
    /* The green block replaces a much larger red/blue ridge. */
    return channel == 1 ? matched > 20 && matched < GPU_PIXELS / 8 : matched > GPU_PIXELS / 8;
}
