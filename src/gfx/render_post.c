/* render_post.c: owns the scaled target pool, HDR bloom and display-stage chain. */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/html5_webgl.h>
#endif

#include "gl.h"
#include "glsl.h"
#include "nn3d/quality.h"
#include "render_temporal.h"
#include "render_aa.h"
#include "render_metrics.h"
#include "render_motion.h"
#include "render_post.h"
#include "render_units.h"

enum {
    RENDER_POST_TRIANGLE_VERTICES = 3,
    RENDER_EFFECT_OUTPUTS = RENDER_GAME_STAGES + 1, /* Include the original display. */
    RENDER_EFFECT_SLOTS = RENDER_EFFECT_OUTPUTS + 1 /* Also allow an FXAA target. */
};

/* The oversized triangle covers the viewport without an internal diagonal. */
static const char RENDER_POST_VERTEX[] =
    "out vec2 v_uv;\n"
    "void main() {\n"
    "    const vec2 uv[3] = vec2[3](vec2(0,0), vec2(2,0), vec2(0,2));\n"
    "    v_uv = uv[gl_VertexID];\n"
    "    gl_Position = vec4(v_uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* Narkowicz ACES fit and the minimal AgX approximation by Benjamin Wrensch.
 * AgX returns linear values so both operators share the same sRGB transfer.
 * Interleaved gradient noise is deterministic, with amplitude below half a code. */
static const char RENDER_OUTPUT_FRAGMENT[] =
    "in vec2 v_uv;\n"
    "uniform highp sampler2D u_scene;\n"
    "uniform float u_exposure;\n"
    "uniform int u_tone;\n"
    "uniform vec2 u_image;\n"
    "out vec4 f_color;\n"
    "vec3 agx(vec3 x)\n"
    "{\n"
    "    const mat3 inset = mat3(0.84248, 0.04233, 0.04238,\n"
    "                            0.07843, 0.87847, 0.07843,\n"
    "                            0.07909, 0.07916, 0.87914);\n"
    "    x = clamp((log2(max(inset * x, vec3(1e-8))) + 12.47393) / 16.5, 0.0, 1.0);\n"
    "    vec3 x2 = x * x;\n"
    "    vec3 x4 = x2 * x2;\n"
    "    vec3 y = 15.5*x4*x2 - 40.14*x4*x + 31.96*x4 - 6.868*x2*x\n"
    "           + 0.4298*x2 + 0.1191*x - 0.00232;\n"
    "    return pow(max(inverse(inset) * y, vec3(0.0)), vec3(2.2));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec3 x = clamp(texture(u_scene, v_uv).rgb * u_exposure, 0.0, 65504.0);\n"
    "    if (u_tone == 0)\n"
    "        x = x * (2.51*x + 0.03) / (x * (2.43*x + 0.59) + 0.14);\n"
    "    else if (u_tone == 1)\n"
    "        x = agx(x);\n"
    "    if (u_image.x != 1.0) x = (x - 0.18) * u_image.x + 0.18;\n"
    "    if (u_image.y != 1.0) {\n"
    "        float grey = dot(x, vec3(0.2126, 0.7152, 0.0722));\n"
    "        x = mix(vec3(grey), x, u_image.y);\n"
    "    }\n"
    "    x = max(x, vec3(0.0));\n"
    "    x = mix(1.055 * pow(x, vec3(1.0/2.4)) - 0.055, 12.92*x,\n"
    "            lessThanEqual(x, vec3(0.0031308)));\n"
    "    float phase = dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715));\n"
    "    float noise = fract(52.9829189 * fract(phase)) - 0.5;\n"
    "    f_color = vec4(x + noise * (0.98 / 255.0), 1.0);\n"
    "}\n";

_Static_assert(RENDER_TONE_ACES == 0 && RENDER_TONE_AGX == 1, "GLSL tone selectors");

/* A plan names the required outputs without allocating or discarding any attachments. */
typedef struct {
    int32_t width_px;
    int32_t height_px;
    bool floating;
} render_request_t;

/* Slot zero is post_target. Subsequent slots are RGBA8 pool entries after bloom.
 * A slot can be overwritten only after the last draw sampling its current value. */
typedef struct {
    render_request_t outputs[RENDER_EFFECT_SLOTS];
    size_t last_read[RENDER_EFFECT_SLOTS];
    size_t count;
} render_stage_pool_t;

/* The source is always the preceding result unless the caller selected the original
 * display image. The destination is NULL only for the final full-size draw. */
typedef struct {
    const render_post_t *program;
    uint32_t source;
    uint32_t secondary;
    const render_target_t *target;
} render_link_t;

/* Keep the previous float scene available if both replacement formats fail. */
static render_status_t render_post_prepare_scene(renderer_t *renderer, const render_pass_t *pass);

/* Collect scaled requests in downsample then reconstruction order. */
static void render_collect_bloom(render_request_t *requests, size_t count,
                                  const render_pass_t *pass);

/* Combine a single level with the next higher resolution. */
static GLuint render_upscale_level(renderer_t *renderer, GLuint source, size_t index,
                                    float strength);

/* Select the explicit game stage or the implicit full-resolution post stage. */
static render_stage_t render_choose_stage(const render_pass_t *pass, size_t index);

/* Count the optional legacy final effect with the ordered display stages. */
static size_t render_count_stages(const render_pass_t *pass);

/* Prepare all intermediate targets before drawing into the scene. */
static render_status_t render_prepare_targets(renderer_t *renderer, const render_pass_t *pass);

/* Fill the writable tail after bloom with one request per physical game target. */
static size_t render_collect_stages(renderer_t *renderer, render_request_t *requests,
                                    const render_pass_t *pass);

/* Number game draws from one. Record the last consumer of each logical colour. */
static void render_stage_lifetimes(size_t *last_read, const render_pass_t *pass);

/* Choose a compatible expired slot or return the append position in the borrowed plan. */
static size_t render_find_stage_slot(const render_stage_pool_t *pool, render_request_t request,
                                     size_t step);

/* Release unused attachments from earlier chains after the new pool is complete. */
static void render_trim_pool(renderer_t *renderer, bool display);

/* Describe a scaled output, rounding each dimension up to at least one pixel. */
static render_request_t render_plan_target(const render_pass_t *pass, uint32_t divisor,
                                           bool floating);

/* Reserve every reusable output before fitting replacements for the remaining requests. */
static render_status_t render_fit_pool(renderer_t *renderer, const render_pass_t *pass,
                                       const render_request_t *requests, size_t count);

/* Exchange two target records without reallocating their attachments. */
static void render_swap_targets(renderer_t *renderer, size_t left, size_t right);

/* True when the existing target can serve this output without allocation. */
static bool render_is_target_match(const render_target_t *target, render_request_t request);

/* Reserve an exact size/format match before any new allocations. */
static bool render_reserve_target(renderer_t *renderer, const bool *reserved, size_t slot,
                                  render_request_t request);

/* Fit a single missing scaled output. Report attachment failures as RENDER_ERR_GL. */
static render_status_t render_fit_output(renderer_t *renderer, const render_pass_t *pass,
                                          size_t slot, render_request_t request);

/* On a format change, keep the old attachment if the unused tail has room. */
static void render_preserve_target(renderer_t *renderer, size_t slot, size_t count, bool floating);

/* Count only allocated GL names, including partial allocations on a failed resize. */
static size_t render_count_objects(const render_target_t *target);

/* Retire every attachment of an allocated or partial framebuffer. */
static void render_target_deinit(renderer_t *renderer, render_target_t *target);

/* Reuse a complete target or replace it only after its new attachments validate. */
static render_status_t render_post_fit(renderer_t *renderer, render_target_t *target,
                                         const render_pass_t *pass, bool floating);

/* Scene and planar views each need depth. Fullscreen passes only need colour. */
static render_status_t render_post_allocate(renderer_t *renderer, render_target_t *target,
                                            const render_pass_t *pass, bool scene);

/* One non-overlapping asynchronous query per group, only in stage timing mode. */
static bool render_begin_group(renderer_t *renderer, perf_post_group_t group);

/* Reconstruct the linear scene from the five levels into the last bloom target. */
static GLuint render_draw_bloom(renderer_t *renderer, float strength);

/* Submit the display transform with FXAA before any game stage. */
static void render_draw_display(renderer_t *renderer, const render_pass_t *pass,
                                GLuint scene, GLuint destination);

/* Submit game effects in order, starting after the active bloom targets. */
static void render_draw_stages(renderer_t *renderer, const render_pass_t *pass,
                               GLuint destination, size_t next);

/* Resolve a non-final stage relative to the active bloom prefix, including fallback. */
static const render_target_t *render_stage_target(const renderer_t *renderer, size_t base,
                                                   size_t index);

/* Submit one data-defined display-space draw, setting the optional game uniforms. */
static void render_draw_link(renderer_t *renderer, const render_pass_t *pass,
                             render_link_t link, GLuint destination);

/* Bind a target and its viewport for a fullscreen draw. */
static void render_bind_destination(const render_target_t *target);

/* Fit the temporal pair or release its storage when disabled. */
static render_status_t render_history_fit(renderer_t *renderer, const render_pass_t *pass);

/* Attach either a sampleable depth texture or an ordinary depth renderbuffer. */
static void render_attach_depth(renderer_t *renderer, const render_target_t *target,
                                int32_t width, int32_t height);

/* Cache locations on the caller's linked program only after a successful build. */
static void render_post_cache(render_post_t *post);

render_status_t render_output_init(renderer_t *renderer)
{
    if (renderer == NULL)
        return RENDER_ERR_ARG;
    render_post_t *output = &renderer->output;
    render_status_t status = render_post_init(output, RENDER_OUTPUT_FRAGMENT);
    if (status != RENDER_OK)
        return status;
    glGetIntegerv(GL_MAX_SAMPLES, &renderer->max_samples);
    renderer->output_exposure = shader_uniform(output->shader, "u_exposure");
    renderer->output_tone = shader_uniform(output->shader, "u_tone");
    renderer->output_image = shader_uniform(output->shader, "u_image");
#ifdef __EMSCRIPTEN__
    renderer->float_supported = emscripten_webgl_enable_extension(
        emscripten_webgl_get_current_context(), "EXT_color_buffer_float");
#else
    renderer->float_supported = true;
#endif
    return RENDER_OK;
}

render_status_t render_post_init(render_post_t *post, const char *fragment)
{
    if (post == NULL || fragment == NULL)
        return RENDER_ERR_ARG;
    *post = (render_post_t){0};
    shader_status_t status = shader_build(&post->shader, RENDER_POST_VERTEX, fragment);
    if (status != SHADER_OK)
        return RENDER_ERR_SHADER;
    render_post_cache(post);
    return RENDER_OK;
}

render_status_t render_post_submit(render_post_t *post, const char *fragment)
{
    if (!post || !fragment || render_post_is_live(post) || post->pending.program)
        return RENDER_ERR_ARG;
    shader_status_t status = shader_job_submit(&post->pending, RENDER_POST_VERTEX, fragment);
    return status == SHADER_OK ? RENDER_OK : RENDER_ERR_SHADER;
}

render_status_t render_post_poll(render_post_t *post)
{
    if (!post)
        return RENDER_ERR_ARG;
    if (render_post_is_live(post))
        return RENDER_OK;
    if (!post->pending.program)
        return RENDER_ERR_ARG;
    shader_status_t status = shader_job_poll(&post->pending, &post->shader);
    if (status == SHADER_PENDING)
        return RENDER_PENDING;
    if (status != SHADER_OK)
        return RENDER_ERR_SHADER;
    render_post_cache(post);
    return RENDER_OK;
}

bool render_post_is_live(const render_post_t *post)
{
    return post != NULL && post->shader.program != 0;
}

void render_post_deinit(render_post_t *post)
{
    if (!post)
        return;
    shader_job_deinit(&post->pending);
    shader_deinit(&post->shader);
}

render_status_t render_target_begin(renderer_t *renderer, int32_t *out_destination,
                                    const render_pass_t *pass, bool planar)
{
    assert(renderer != NULL && out_destination != NULL && pass != NULL);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, out_destination);
    render_pass_t scene = *pass;
    scene.width_px = quality_scene_pixels(pass->width_px, pass->scene_percent);
    scene.height_px = quality_scene_pixels(pass->height_px, pass->scene_percent);
    render_status_t status = render_post_prepare_scene(renderer, &scene);
    if (status == RENDER_OK && planar)
        status = render_post_fit(renderer, &renderer->planar.target, &scene,
                                 renderer->scene_target.floating);
    bool hybrid = planar && pass->hybrid_reflections;
    if (status == RENDER_OK && hybrid)
        status = render_post_fit(renderer, &renderer->planar.snapshot, &scene,
                                 renderer->scene_target.floating);
    if (!hybrid && renderer->planar.snapshot.framebuffer)
        render_target_deinit(renderer, &renderer->planar.snapshot);
    if (!planar && renderer->planar.target.framebuffer) {
        render_target_deinit(renderer, &renderer->planar.target);
        renderer->planar.captured = (planar_view_t){0};
    }
    if (status == RENDER_OK)
        status = render_history_fit(renderer, pass);
    if (status == RENDER_OK && pass->fxaa)
        status = render_fxaa_prepare(renderer);
    if (status == RENDER_OK)
        status = render_prepare_targets(renderer, pass);
    if (status == RENDER_OK)
        status = render_aa_begin(renderer, pass);
    if (status != RENDER_OK) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)*out_destination);
        return status;
    }
    return RENDER_OK;
}

void render_post_present(renderer_t *renderer, const render_pass_t *pass,
                         int32_t destination)
{
    assert(renderer != NULL && pass != NULL && renderer->scene_target.color != 0);
    render_aa_resolve(renderer);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    /* Every fullscreen draw uses gl_VertexID. A core context still needs one live VAO. */
    glBindVertexArray(renderer->line_vao);
    renderer->stats.stages_requested = pass->measure_stages;
    GLuint scene = renderer->scene_target.color;
    size_t next = 0;
    /* Only a complete bloom pyramid puts float targets first in the active chain. */
    renderer->stats.bloom_active = renderer->pool_used && renderer->pool[0].floating;
    if (renderer->stats.bloom_active) {
        scene = render_draw_bloom(renderer, pass->env.bloom_strength);
        next = RENDER_BLOOM_STAGES;
    }
    size_t count = render_count_stages(pass);
    bool timing = render_begin_group(renderer, PERF_OUTPUT);
    if (pass->temporal)
        scene = render_temporal_draw(renderer, scene);
    render_draw_display(renderer, pass, scene, (GLuint)destination);
    if (pass->fxaa) {
        render_link_t filter = {
            .program = &renderer->fxaa, .source = renderer->post_target.color,
            .target = count ? &renderer->pool[next] : NULL
        };
        render_draw_link(renderer, pass, filter, (GLuint)destination);
    }
    if (timing)
        render_timer_end(&renderer->stage_timers[PERF_OUTPUT]);

    if (count > 0)
        render_draw_stages(renderer, pass, (GLuint)destination, next);
    render_bind_texture(renderer, GL_TEXTURE_2D, 0);
    glBindVertexArray(0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
}

void render_output_deinit(renderer_t *renderer)
{
    assert(renderer != NULL);
    for (size_t i = 0; i < PERF_POST_GROUPS; i++)
        render_timer_deinit(&renderer->stage_timers[i]);
    for (size_t i = 0; i < RENDER_POOL_TARGETS; i++)
        render_target_deinit(renderer, &renderer->pool[i]);
    render_aa_deinit(renderer);
    for (size_t i = 0; i < RENDER_HISTORY_TARGETS; i++)
        render_target_deinit(renderer, &renderer->temporal.history[i]);
    render_motion_deinit(renderer);
    render_post_deinit(&renderer->temporal.resolve);
    renderer->temporal = (render_temporal_t){0};
    render_target_deinit(renderer, &renderer->planar.target);
    render_target_deinit(renderer, &renderer->planar.snapshot);
    render_target_deinit(renderer, &renderer->post_target);
    render_target_deinit(renderer, &renderer->scene_target);
    render_post_deinit(&renderer->downsample);
    render_post_deinit(&renderer->upsample);
    render_post_deinit(&renderer->output);
    renderer->pool_used = 0;
    assert(renderer->target_objects == 0);
}

static render_status_t render_post_prepare_scene(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer != NULL && pass != NULL);
    bool floating = renderer->float_supported && !pass->force_rgba8;
    render_target_t *scene = &renderer->scene_target;
    render_status_t status = render_post_fit(renderer, scene, pass, floating);
    if (floating && status != RENDER_OK) {
        status = render_post_fit(renderer, scene, pass, false);
        /* If both replacements fail, the old float target is still usable. */
        if (status == RENDER_OK)
            renderer->float_supported = false;
    }
    if (status == RENDER_OK && !scene->floating && !renderer->fallback_logged) {
        fprintf(stderr, "Using RGBA8 scene colour (%s)\n",
                pass->force_rgba8 ? "forced" : "RGBA16F unavailable");
        renderer->fallback_logged = true;
    }
    return status;
}

static render_status_t render_post_fit(renderer_t *renderer, render_target_t *target,
                                         const render_pass_t *pass, bool floating)
{
    assert(renderer != NULL && target != NULL && pass != NULL);
    bool depth = (target == &renderer->scene_target && pass->temporal) ||
                 target == &renderer->planar.snapshot;
    if (target->depth_texture == depth &&
        render_is_target_match(target, render_plan_target(pass, 1, floating)))
        return RENDER_OK;
    bool scene = target == &renderer->scene_target || target == &renderer->planar.target || depth;
    render_target_t replacement = {.floating = floating, .depth_texture = depth};
    render_status_t status = render_post_allocate(renderer, &replacement, pass, scene);
    if (status != RENDER_OK) {
        render_target_deinit(renderer, &replacement);
        return status;
    }
    render_target_deinit(renderer, target);
    *target = replacement;
    if (target == &renderer->planar.target)
        renderer->planar.captured = (planar_view_t){0};
    return RENDER_OK;
}

render_status_t render_prepare_bloom(renderer_t *renderer)
{
    assert(renderer != NULL);
    if (render_post_is_live(&renderer->upsample))
        return RENDER_OK;
    render_status_t status = render_post_init(&renderer->downsample, GLSL_BLOOM_DOWN);
    if (status != RENDER_OK)
        return status;
    status = render_post_init(&renderer->upsample, GLSL_BLOOM_UP);
    if (status != RENDER_OK) {
        render_post_deinit(&renderer->downsample);
        return status;
    }
    shader_t up = renderer->upsample.shader;
    renderer->first_level = shader_uniform(renderer->downsample.shader, "u_first");
    renderer->detail_sampler = shader_uniform(up, "u_detail");
    renderer->blend_weight = shader_uniform(up, "u_weight");
    return RENDER_OK;
}

static render_status_t render_prepare_targets(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer != NULL && pass != NULL);
    assert(pass->stage_count <= RENDER_GAME_STAGES);
    renderer->pool_used = 0;
    render_request_t requests[RENDER_POOL_TARGETS] = {0};
    size_t count = 0;
    render_status_t status = RENDER_OK;
    if (pass->env.bloom_strength > 0 && renderer->scene_target.floating) {
        status = render_prepare_bloom(renderer);
        if (status != RENDER_OK)
            return status;
        count = RENDER_BLOOM_STAGES;
        render_collect_bloom(requests, count, pass);
    }
    bool game = render_count_stages(pass) != 0;
    if (game || pass->fxaa) {
        status = render_post_fit(renderer, &renderer->post_target, pass, false);
        if (status != RENDER_OK)
            return status;
    }
    if (game)
        count += render_collect_stages(renderer, requests + count, pass);
    status = render_fit_pool(renderer, pass, requests, count);
    if (status == RENDER_OK && pass->reuse_stage_targets)
        render_trim_pool(renderer, game || pass->fxaa);
    return status;
}

static size_t render_collect_stages(renderer_t *renderer, render_request_t *requests,
                                    const render_pass_t *pass)
{
    assert(renderer && requests && pass && render_count_stages(pass));
    assert(pass->stage_count <= RENDER_GAME_STAGES);
    size_t last_read[RENDER_EFFECT_OUTPUTS] = {0};
    render_stage_lifetimes(last_read, pass);
    render_stage_pool_t pool = {.count = 1};
    pool.outputs[0] = render_plan_target(pass, 1, false);
    if (pass->fxaa) {
        pool.outputs[1] = pool.outputs[0];
        pool.count++;
    }
    pool.last_read[pool.count - 1] = last_read[0];
    const render_stage_t *stages = pass->stages;
    size_t count = render_count_stages(pass);
    for (size_t i = 0; i + 1 < count; i++) {
        render_request_t request = render_plan_target(pass, stages[i].divisor, false);
        size_t slot = pass->reuse_stage_targets ?
            render_find_stage_slot(&pool, request, i + 1) : pool.count;
        assert(slot < RENDER_EFFECT_SLOTS);
        if (slot == pool.count)
            pool.count++;
        pool.outputs[slot] = request;
        pool.last_read[slot] = last_read[i + 1];
        renderer->stage_slots[i] = slot;
    }
    size_t used = pool.count - 1;
    memcpy(requests, pool.outputs + 1, used * sizeof(*requests));
    return used;
}

static void render_stage_lifetimes(size_t *last_read, const render_pass_t *pass)
{
    assert(last_read && pass && pass->stage_count <= RENDER_GAME_STAGES);
    const render_stage_t *stages = pass->stages;
    last_read[0] = 1;
    for (size_t i = 0; i < pass->stage_count; i++) {
        size_t step = i + 1;
        last_read[step] = step + 1;
        if (stages[i].input == RENDER_DISPLAY)
            last_read[0] = step;
        if (stages[i].secondary)
            last_read[stages[i].secondary] = step;
    }
}

static size_t render_find_stage_slot(const render_stage_pool_t *pool, render_request_t request,
                                     size_t step)
{
    assert(pool && pool->count < RENDER_EFFECT_SLOTS);
    assert(step && !request.floating);
    for (size_t i = 0; i < pool->count; i++) {
        render_request_t existing = pool->outputs[i];
        if (pool->last_read[i] < step && existing.width_px == request.width_px &&
            existing.height_px == request.height_px)
            return i;
    }
    return pool->count;
}

static void render_trim_pool(renderer_t *renderer, bool display)
{
    assert(renderer && renderer->pool_used <= RENDER_POOL_TARGETS);
    if (!display && renderer->post_target.framebuffer)
        render_target_deinit(renderer, &renderer->post_target);
    for (size_t i = renderer->pool_used; i < RENDER_POOL_TARGETS; i++) {
        if (renderer->pool[i].framebuffer)
            render_target_deinit(renderer, &renderer->pool[i]);
    }
}

static void render_collect_bloom(render_request_t *requests, size_t count,
                                  const render_pass_t *pass)
{
    assert(requests != NULL && pass != NULL && count == RENDER_BLOOM_STAGES);
    for (size_t i = 0; i < count; ++i) {
        size_t level = i < RENDER_BLOOM_LEVELS ? i + 1 : count - i - 1;
        requests[i] = render_plan_target(pass, 1u << level, true);
    }
}

static render_request_t render_plan_target(const render_pass_t *pass, uint32_t divisor,
                                           bool floating)
{
    assert(pass != NULL && divisor > 0);
    return (render_request_t){
        .width_px = 1 + (pass->width_px - 1) / (int32_t)divisor,
        .height_px = 1 + (pass->height_px - 1) / (int32_t)divisor,
        .floating = floating
    };
}

static render_status_t render_fit_pool(renderer_t *renderer, const render_pass_t *pass,
                                       const render_request_t *requests, size_t count)
{
    assert(renderer != NULL && requests != NULL && pass != NULL);
    assert(count <= RENDER_POOL_TARGETS);
    bool reserved[RENDER_POOL_TARGETS] = {false};
    for (size_t i = 0; i < count; i++)
        reserved[i] = render_reserve_target(renderer, reserved, i, requests[i]);

    size_t skip = 0;
    for (size_t i = 0; i < count; i++) {
        if (reserved[i] || (skip && requests[i].floating))
            continue;
        render_preserve_target(renderer, i, count, requests[i].floating);
        render_status_t status = render_fit_output(renderer, pass, i, requests[i]);
        if (status != RENDER_OK && !requests[i].floating)
            return status;
        if (status != RENDER_OK)
            skip = RENDER_BLOOM_STAGES;
    }
    /* An incomplete optional pyramid leaves the HDR scene and game stages usable. */
    if (skip) {
        for (size_t i = skip; i < count; i++)
            render_swap_targets(renderer, i - skip, i);
    }
    renderer->pool_used = count - skip;
    return RENDER_OK;
}

static void render_swap_targets(renderer_t *renderer, size_t left, size_t right)
{
    assert(renderer != NULL && left < RENDER_POOL_TARGETS && right < RENDER_POOL_TARGETS);
    render_target_t target = renderer->pool[left];
    renderer->pool[left] = renderer->pool[right];
    renderer->pool[right] = target;
}

static bool render_is_target_match(const render_target_t *target, render_request_t request)
{
    assert(target != NULL && request.width_px > 0 && request.height_px > 0);
    return target->width_px == request.width_px && target->height_px == request.height_px &&
           target->floating == request.floating;
}

static bool render_reserve_target(renderer_t *renderer, const bool *reserved, size_t slot,
                                  render_request_t request)
{
    assert(renderer != NULL && reserved != NULL && slot < RENDER_POOL_TARGETS);
    assert(!reserved[slot]);
    /* A stable chain already owns the right output in every slot. */
    if (render_is_target_match(&renderer->pool[slot], request))
        return true;
    for (size_t i = 0; i < RENDER_POOL_TARGETS; i++) {
        if (reserved[i] || !render_is_target_match(&renderer->pool[i], request))
            continue;
        render_swap_targets(renderer, slot, i);
        return true;
    }
    return false;
}

static render_status_t render_fit_output(renderer_t *renderer, const render_pass_t *pass,
                                          size_t slot, render_request_t request)
{
    assert(renderer != NULL && pass != NULL && slot < RENDER_POOL_TARGETS);
    render_pass_t size = *pass;
    size.width_px = request.width_px;
    size.height_px = request.height_px;
    return render_post_fit(renderer, &renderer->pool[slot], &size, request.floating);
}

static void render_preserve_target(renderer_t *renderer, size_t slot, size_t count, bool floating)
{
    assert(renderer != NULL && slot < count && count <= RENDER_POOL_TARGETS);
    const render_target_t *old = &renderer->pool[slot];
    if (!old->framebuffer || old->floating == floating)
        return;
    for (size_t i = count; i < RENDER_POOL_TARGETS; i++) {
        if (!renderer->pool[i].framebuffer) {
            render_swap_targets(renderer, slot, i);
            return;
        }
    }
}

static bool render_begin_group(renderer_t *renderer, perf_post_group_t group)
{
    assert(renderer != NULL && group < PERF_POST_GROUPS);
    return renderer->stats.stages_requested &&
           render_measure_begin(renderer, &renderer->stage_timers[group],
                                &renderer->stats.stages[group]);
}

static void render_bind_destination(const render_target_t *target)
{
    assert(target != NULL && target->framebuffer != 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target->framebuffer);
    glViewport(0, 0, target->width_px, target->height_px);
}

static GLuint render_draw_bloom(renderer_t *renderer, float strength)
{
    assert(renderer != NULL && renderer->pool_used >= RENDER_BLOOM_STAGES);
    assert(strength > 0 && strength <= 1);
    bool timing = render_begin_group(renderer, PERF_BLOOM);
    GLuint source = renderer->scene_target.color;
    render_bind_program(renderer, renderer->downsample.shader);
    for (size_t i = 0; i < RENDER_BLOOM_LEVELS; i++) {
        render_bind_destination(&renderer->pool[i]);
        glUniform1i(renderer->first_level, i == 0);
        render_post_draw_triangle(renderer, &renderer->downsample, source);
        source = renderer->pool[i].color;
    }
    render_bind_program(renderer, renderer->upsample.shader);
    glUniform1i(renderer->detail_sampler, RENDER_UNIT_DETAIL);
    for (size_t i = RENDER_BLOOM_LEVELS; i < RENDER_BLOOM_STAGES; i++)
        source = render_upscale_level(renderer, source, i, strength);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_DETAIL);
    render_bind_texture(renderer, GL_TEXTURE_2D, 0);
    if (timing)
        render_timer_end(&renderer->stage_timers[PERF_BLOOM]);
    return source;
}

static GLuint render_upscale_level(renderer_t *renderer, GLuint source, size_t index,
                                    float strength)
{
    assert(renderer != NULL && source != 0);
    assert(index >= RENDER_BLOOM_LEVELS && index < RENDER_BLOOM_STAGES);
    size_t level = RENDER_BLOOM_STAGES - index - 1;
    GLuint detail = level ? renderer->pool[level - 1].color : renderer->scene_target.color;
    /* Mean of levels seen so far. The last pass mixes into the original HDR scene. */
    float levels = (float)(RENDER_BLOOM_LEVELS - level);
    glUniform1f(renderer->blend_weight, level ? levels / (levels + 1) : strength);
    render_bind_destination(&renderer->pool[index]);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_DETAIL);
    render_bind_texture(renderer, GL_TEXTURE_2D, detail);
    render_post_draw_triangle(renderer, &renderer->upsample, source);
    return renderer->pool[index].color;
}

static void render_draw_link(renderer_t *renderer, const render_pass_t *pass,
                             render_link_t link, GLuint destination)
{
    assert(renderer != NULL && pass != NULL);
    assert(link.program != NULL);
    int32_t width = pass->width_px;
    int32_t height = pass->height_px;
    const render_target_t *target = link.target;
    if (target != NULL) {
        width = target->width_px;
        height = target->height_px;
        destination = target->framebuffer;
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, destination);
    glViewport(0, 0, width, height);
    const render_post_t *program = link.program;
    render_bind_program(renderer, program->shader);
    if (program->resolution >= 0)
        glUniform2f(program->resolution, (float)width, (float)height);
    if (program->time >= 0)
        glUniform1f(program->time, pass->time_s);
    if (link.secondary) {
        assert(program->stage_sampler >= 0);
        glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_DETAIL);
        render_bind_texture(renderer, GL_TEXTURE_2D, link.secondary);
        glUniform1i(program->stage_sampler, RENDER_UNIT_DETAIL);
    }
    render_post_draw_triangle(renderer, link.program, link.source);
}

static void render_draw_display(renderer_t *renderer, const render_pass_t *pass,
                                GLuint scene, GLuint destination)
{
    assert(renderer != NULL && pass != NULL && scene != 0);
    bool intermediate = pass->fxaa || render_count_stages(pass) != 0;
    GLuint target = intermediate ? renderer->post_target.framebuffer : destination;
    if (pass->scene_percent && !pass->temporal)
        glViewport(0, 0, pass->width_px, pass->height_px);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
    render_bind_program(renderer, renderer->output.shader);
    glUniform1f(renderer->output_exposure, pass->env.exposure);
    glUniform1i(renderer->output_tone, (GLint)pass->env.tone);
    appearance_image_t image = pass->appearance->image;
    glUniform2f(renderer->output_image, image.contrast, image.saturation);
    render_post_draw_triangle(renderer, &renderer->output, scene);
}

static void render_draw_stages(renderer_t *renderer, const render_pass_t *pass,
                               GLuint destination, size_t next)
{
    assert(renderer != NULL && pass != NULL && next <= renderer->pool_used);
    bool timing = render_begin_group(renderer, PERF_EFFECTS);
    size_t count = render_count_stages(pass);
    GLuint display = renderer->post_target.color;
    if (pass->fxaa) {
        assert(next < renderer->pool_used);
        display = renderer->pool[next].color;
    }
    GLuint previous = display;
    GLuint outputs[RENDER_EFFECT_OUTPUTS] = {0};
    for (size_t i = 0; i < count; i++) {
        render_stage_t stage = render_choose_stage(pass, i);
        render_link_t link = {
            .secondary = outputs[stage.secondary],
            .program = stage.program,
            .source = stage.input == RENDER_DISPLAY ? display : previous,
            .target = i + 1 == count ? NULL : render_stage_target(renderer, next, i)
        };
        render_draw_link(renderer, pass, link, destination);
        if (link.target != NULL) {
            previous = link.target->color;
            outputs[i + 1] = previous;
        }
    }
    if (timing)
        render_timer_end(&renderer->stage_timers[PERF_EFFECTS]);
}

static const render_target_t *render_stage_target(const renderer_t *renderer, size_t base,
                                                   size_t index)
{
    assert(renderer && index < RENDER_GAME_STAGES);
    size_t slot = renderer->stage_slots[index];
    if (slot == 0)
        return &renderer->post_target;
    assert(base + slot - 1 < renderer->pool_used);
    return &renderer->pool[base + slot - 1];
}

static render_stage_t render_choose_stage(const render_pass_t *pass, size_t index)
{
    assert(pass != NULL && index < render_count_stages(pass));
    if (index < pass->stage_count) {
        const render_stage_t *stages = pass->stages;
        return stages[index];
    }
    return (render_stage_t){.program = pass->post, .input = RENDER_PREVIOUS, .divisor = 1};
}

static size_t render_count_stages(const render_pass_t *pass)
{
    assert(pass != NULL);
    return pass->stage_count + (pass->post != NULL);
}

void render_post_draw_triangle(renderer_t *renderer, const render_post_t *post,
                                uint32_t texture)
{
    assert(renderer != NULL && post != NULL && texture != 0);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_SCENE);
    render_bind_texture(renderer, GL_TEXTURE_2D, texture);
    glUniform1i(post->scene_sampler, RENDER_UNIT_SCENE);
#ifdef NN3D_DRAW_TRACE
    render_trace_begin(renderer, RENDER_TRACE_POST, 0, NN_REF_NONE);
#endif
    glDrawArrays(GL_TRIANGLES, 0, RENDER_POST_TRIANGLE_VERTICES);
#ifdef NN3D_DRAW_TRACE
    render_trace_end(renderer);
#endif
    renderer->stats.draw_calls++;
    renderer->stats.triangles++;
}

static size_t render_count_objects(const render_target_t *target)
{
    assert(target != NULL);
    size_t names = target->framebuffer != 0;
    names += target->color != 0;
    names += target->depth != 0;
    return names;
}

static void render_target_deinit(renderer_t *renderer, render_target_t *target)
{
    assert(renderer != NULL && target != NULL);
    size_t owned = render_count_objects(target);
    assert(renderer->target_objects >= owned);
    renderer->target_objects -= owned;
    glDeleteFramebuffers(1, &target->framebuffer);
    if (target->depth_texture)
        glDeleteTextures(1, &target->depth);
    else
        glDeleteRenderbuffers(1, &target->depth);
    glDeleteTextures(1, &target->color);
    *target = (render_target_t){0};
}

static render_status_t render_post_allocate(renderer_t *renderer, render_target_t *target,
                                            const render_pass_t *pass, bool scene)
{
    assert(renderer != NULL && pass != NULL);
    int32_t width = pass->width_px;
    int32_t height = pass->height_px;
    assert(target != NULL && !target->framebuffer && !target->color && !target->depth);
    glGenFramebuffers(1, &target->framebuffer);
    glGenTextures(1, &target->color);
    if (target->depth_texture)
        glGenTextures(1, &target->depth);
    else if (scene)
        glGenRenderbuffers(1, &target->depth);
    renderer->target_objects += render_count_objects(target);
    if (target->framebuffer == 0 || target->color == 0 || (scene && target->depth == 0))
        return RENDER_ERR_GL;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target->framebuffer);
    render_bind_texture(renderer, GL_TEXTURE_2D, target->color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLint format = target->floating ? GL_RGBA16F : GL_RGBA8;
    GLenum type = target->floating ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE;
    glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, GL_RGBA, type, NULL);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           target->color, 0);
    if (scene)
        render_attach_depth(renderer, target, width, height);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return RENDER_ERR_GL;
    target->width_px = width;
    target->height_px = height;
    return RENDER_OK;
}

static void render_attach_depth(renderer_t *renderer, const render_target_t *target,
                                int32_t width, int32_t height)
{
    assert(target && target->depth);
    if (!target->depth_texture) {
        glBindRenderbuffer(GL_RENDERBUFFER, target->depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
        glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                  target->depth);
        return;
    }
    render_bind_texture(renderer, GL_TEXTURE_2D, target->depth);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, width, height, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                           target->depth, 0);
}

static render_status_t render_history_fit(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass);
    render_temporal_t *state = &renderer->temporal;
    if (!pass->motion_vectors && state->motion)
        render_motion_release(renderer);
    if (!pass->temporal) {
        if (state->history[0].color) {
            for (size_t i = 0; i < RENDER_HISTORY_TARGETS; i++)
                render_target_deinit(renderer, &state->history[i]);
        }
        return RENDER_OK;
    }
    render_status_t status = render_temporal_init(state, pass->motion_vectors);
    if (status == RENDER_OK && pass->motion_vectors)
        status = render_motion_fit(renderer, pass->scene);
    bool floating = renderer->scene_target.floating;
    for (size_t i = 0; i < RENDER_HISTORY_TARGETS && status == RENDER_OK; ++i) {
        render_target_t *target = &state->history[i];
        if (!render_is_target_match(target, render_plan_target(pass, 1, floating)))
            state->valid = false;
        status = render_post_fit(renderer, target, pass, floating);
    }
    return status;
}

static void render_post_cache(render_post_t *post)
{
    assert(post && render_post_is_live(post));
    assert(!post->pending.program);
    post->scene_sampler = shader_uniform(post->shader, "u_scene");
    post->stage_sampler = shader_uniform(post->shader, "u_stage");
    post->resolution = shader_uniform(post->shader, "u_resolution");
    post->time = shader_uniform(post->shader, "u_time");
}
