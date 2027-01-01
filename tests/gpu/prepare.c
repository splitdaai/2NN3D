/* Test selective program preparation without allocating targets. */
#include <stdio.h>
#include <stdlib.h>

#include "gpu.h"

/* Check the initial set, individual feature selection and cache reuse. */
static bool gpu_preparation(renderer_t *renderer);

/* Prior preparation without specialization must leave both optional slots untouched.
 * Request both without a scene, then verify that repeating the request reuses each link. */
static bool gpu_prepare_variants(renderer_t *renderer);

/* Require both hybrid settings without supplying a scene, plane data or dimensions. */
static bool gpu_prepare_hybrid(renderer_t *renderer);

/* Reject incompatible samples before linking, then reuse the resolve without history. */
static bool gpu_prepare_temporal(renderer_t *renderer);

gpu_status_t gpu_check_prepare(void)
{
    renderer_t *renderer = calloc(1, sizeof(*renderer));
    if (!renderer)
        return GPU_ERR_ALLOC;
    bool ok = render_init(renderer) == RENDER_OK && gpu_preparation(renderer) &&
              gpu_prepare_variants(renderer) && gpu_prepare_hybrid(renderer);
    render_deinit(renderer);
    free(renderer);
    ok = ok && render_device_is_ok();
    printf("%s program warmup\n", ok ? "PASS" : "FAIL");
    return ok ? GPU_OK : GPU_ERR_RENDER;
}

static bool gpu_preparation(renderer_t *r)
{
    if (!r->mesh.shader.program || !r->line.program || !r->output.shader.program ||
        r->lit_mesh.shader.program || r->day.program || r->sky.program || r->instances.vao ||
        r->cutout_shadow.program || r->fxaa.shader.program)
        return false;
    render_pass_t features = {.env = {.shadow = {.strength = 1}}};
    if (render_prepare(r, NULL) != RENDER_ERR_ARG || render_prepare(r, &features) != RENDER_OK ||
        !r->cutout_shadow.program || r->lit_mesh.shader.program || r->instances.vao)
        return false;
    uint32_t shadow = r->cutout_shadow.program;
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
