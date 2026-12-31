/* Measure linear history blending at a one-pixel edge and exercise lifetime changes. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/color.h"
#include "nn3d/mesh_gpu.h"

enum {
    CENTRE = GPU_HEIGHT / 2 * GPU_WIDTH + GPU_WIDTH / 2,
    /* At 90 degrees vertically a unit half-width at depth 3 spans exactly 30 pixels. */
    EDGE = CENTRE + GPU_HEIGHT / 6 - 1,
    EDGE_ROWS = 16,
    SETTLE_FRAMES = 16,
    TOLERANCE = 2
};

/* Compare both temporal modes in the borrowed fixture against analytic edge coverage. */
static bool temporal_supersample(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Measure one cycle after warmup in the borrowed game. Return false on draw or reuse errors. */
static bool temporal_cycle(game_t *game, float *out_error, render_pass_t pass);

/* Integrate the sloping edge across one column in the borrowed image. */
static float temporal_error(const gpu_frame_t *frame, float intensity);

/* Follow an independently moving surface at a new depth. */
static bool temporal_motion(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Reusing the same slot for a new node must reject matching history. */
static bool temporal_replace(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Check storage lifetime across motion-only cuts, scale changes and mode switches. */
static bool temporal_motion_lifetime(game_t *game, render_pass_t pass);

/* A modest illumination change allows edge reuse but flat interiors clamp immediately. */
static bool temporal_edge(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Subpixel coverage can accumulate at a silhouette without contaminating open sky. */
static bool temporal_silhouette(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Switching from replay to temporal sampling must preserve all four jitter phases. */
static bool temporal_commands(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Match a fresh reference after cuts, rejected draws and disocclusion. */
static bool temporal_reset(game_t *game, render_pass_t pass);

/* Check scene and output sizes, switching back to the ordinary depth attachment. */
static bool temporal_resize(game_t *game, render_pass_t pass);

/* Exercise scene and output resolution with and without adaptive timing. */
static gpu_status_t temporal_scales(game_t *game, render_pass_t pass);

/* Keep the horizon and ray directions fixed at half scene resolution. */
static bool temporal_daylight(game_t *game, render_pass_t pass);

/* Discard allocation and pause timings before they can influence the next tier. */
static bool temporal_adaptive(renderer_t *renderer, render_pass_t pass);

gpu_status_t gpu_check_temporal(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    gpu_quad_t *quad = calloc(1, sizeof(*quad));
    if (!quad)
        return GPU_ERR_ALLOC;
    gpu_status_t status = gpu_quad_init(quad, game, vec_make(1, 1, -3));
    quad->camera.cfg.lens.fov_y_rad = MAT_PI / 2;
    render_pass_t pass = {
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT, .temporal = true,
        .scene = &quad->scene, .camera = &quad->camera, .force_rgba8 = true,
        .env = {.light_dir = {0, 0, -1}, .ambient = 0.2f, .exposure = 1, .tone = RENDER_TONE_NONE}
    };
    if (status == GPU_OK &&
        (!temporal_supersample(game, quad, pass) || !temporal_motion(game, quad, pass))) {
        fprintf(stderr, "FAIL temporal edge reconstruction or motion vectors\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK && !temporal_edge(game, quad, pass)) {
        fprintf(stderr, "FAIL temporal history blend or disocclusion\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK && !temporal_reset(game, pass)) {
        fprintf(stderr, "FAIL temporal reset\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK &&
        (!temporal_silhouette(game, quad, pass) || !temporal_commands(game, quad, pass))) {
        fprintf(stderr, "FAIL temporal silhouette coverage or command bypass\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK)
        status = temporal_scales(game, pass);
    if (status == GPU_OK)
        puts("PASS temporal blend, rejection, reset and dynamic scene scale");
    mesh_deinit(&quad->mesh);
    free(quad);
    return status;
}

static bool temporal_supersample(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad);
    pass.supersample = true;
    pass.temporal = false;
    if (render_prepare(&game->renderer, &pass) != RENDER_ERR_ARG ||
        render_draw(&game->renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.temporal = true;
    if (!temporal_motion(game, quad, pass))
        return false;
    /* Scale by cos(angle) to place the right edge at x = 30 - y / EDGE_ROWS. */
    float angle = atanf(1.0f / (float)EDGE_ROWS);
    quat_t tilt = quat_from_euler(vec_make(0, 0, angle));
    if (scene_set_rotation(&quad->scene, quad->surface, tilt) != SCENE_OK ||
        scene_set_scale(&quad->scene, quad->surface, vec_make(cosf(angle), 1, 1)) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    pass.supersample = false;
    float original = 0;
    if (!temporal_cycle(game, &original, pass))
        return false;
    size_t targets = game->renderer.target_objects;
    pass.supersample = true;
    float improved = 0;
    if (!temporal_cycle(game, &improved, pass) || game->renderer.target_objects != targets)
        return false;
    printf("Edge coverage mean absolute error: four %.4f, sixteen %.4f\n", original, improved);
    if (scene_set_rotation(&quad->scene, quad->surface, quat_identity()) != SCENE_OK ||
        scene_set_scale(&quad->scene, quad->surface, vec_make(1, 1, 1)) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    return improved < 0.065f && improved < 0.8f * original;
}

static bool temporal_cycle(game_t *game, float *out_error, render_pass_t pass)
{
    assert(game && out_error && pass.temporal);
    renderer_t *renderer = &game->renderer;
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    for (size_t i = 0; i < SETTLE_FRAMES; ++i) {
        if (render_draw(renderer, &pass) != RENDER_OK || !renderer->temporal.used)
            return false;
    }
    float error = 0;
    for (size_t i = 0; i < SETTLE_FRAMES; ++i) {
        if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK)
            return false;
        error += temporal_error(&game->candidate, pass.env.ambient);
    }
    *out_error = error / (float)SETTLE_FRAMES;
    if (!pass.supersample)
        return true;
    /* Switch back from a phase beyond the old four-entry table. */
    for (size_t i = 0; i < 6; ++i) {
        if (render_draw(renderer, &pass) != RENDER_OK)
            return false;
    }
    pass.supersample = false;
    return gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           !renderer->temporal.used &&
           !memcmp(&game->candidate, &game->baseline, sizeof(game->candidate));
}

static float temporal_error(const gpu_frame_t *frame, float intensity)
{
    assert(frame && intensity > 0);
    float error = 0;
    for (size_t row = 0; row < EDGE_ROWS; ++row) {
        /* A straight line crossing one column covers its midpoint width in each row. */
        float expected = 1 - ((float)row + 0.5f) / (float)EDGE_ROWS;
        float shown = (float)frame->pixels[EDGE + row * GPU_WIDTH][0] / UINT8_MAX;
        error += fabsf(color_srgb_to_linear(shown) / intensity - expected);
    }
    return error / (float)EDGE_ROWS;
}

static bool temporal_motion(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad);
    renderer_t *renderer = &game->renderer;
    pass.motion_vectors = true;
    pass.temporal = false;
    if (render_prepare(renderer, &pass) != RENDER_ERR_ARG ||
        render_draw(renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.temporal = true;
    if (render_prepare(renderer, &pass) != RENDER_OK ||
        gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    int original = game->baseline.pixels[EDGE][0];
    uint64_t still = renderer->stats.draw_calls;
    /* A six-pixel translation leaves the new edge over old sky. Doubling
     * depth forces the resolve to use the prior object's depth as well. */
    if (scene_set_scale(&quad->scene, quad->surface, vec_make(2, 2, 2)) != SCENE_OK ||
        scene_set_position(&quad->scene, quad->surface, vec_make(0.4f, 0, 0)) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    pass.env.ambient = 0.3f;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK ||
        !renderer->temporal.used || renderer->stats.draw_calls != still + 1)
        return false;
    int current = game->candidate.pixels[CENTRE][0];
    int edge = game->candidate.pixels[EDGE + 6][0];
    if (!(original + TOLERANCE < edge && edge + TOLERANCE < current))
        return false;
    uint64_t moving_binds = renderer->stats.program_binds;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK ||
        renderer->stats.draw_calls != still || renderer->stats.program_binds + 1 != moving_binds)
        return false;
    return temporal_replace(game, quad, pass) && temporal_motion_lifetime(game, pass);
}

static bool temporal_replace(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad);
    scene_t *scene = &quad->scene;
    size_t slot = quad->surface;
    if (scene_remove(scene, slot) != SCENE_OK ||
        scene_add(scene, &quad->surface, NN_NONE) != SCENE_OK || slot != quad->surface ||
        scene_set_drawable(scene, slot, quad->mesh, game->white) != SCENE_OK ||
        scene_set_position(scene, slot, vec_make(0.4f, 0, 0)) != SCENE_OK ||
        scene_set_scale(scene, slot, vec_make(2, 2, 2)) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.env.ambient = 0.4f;
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        !game->renderer.temporal.used)
        return false;
    int current = game->candidate.pixels[CENTRE][0];
    if (abs(game->candidate.pixels[EDGE + 6][0] - current) > TOLERANCE)
        return false;
    if (scene_set_position(scene, slot, vec_zero()) != SCENE_OK ||
        scene_set_scale(scene, slot, vec_make(1, 1, 1)) != SCENE_OK)
        return false;
    scene_update(scene);
    return true;
}

static bool temporal_motion_lifetime(game_t *game, render_pass_t pass)
{
    assert(game && pass.motion_vectors);
    renderer_t *renderer = &game->renderer;
    size_t live = renderer->target_objects;
    pass.reset_history = true;
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    pass.reset_history = false;
    pass.scene_percent = 75;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used ||
        renderer->target_objects != live)
        return false;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || !renderer->temporal.used)
        return false;
    pass.motion_vectors = false;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used ||
        renderer->target_objects + 2 != live)
        return false;
    pass.motion_vectors = true;
    pass.scene_percent = 0;
    return gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           !renderer->temporal.used && renderer->target_objects == live &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static bool temporal_edge(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    renderer_t *renderer = &game->renderer;
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    int original = game->baseline.pixels[EDGE][0];
    /* Move the camera 0.2 m to the left. The prior edge lies six pixels away
     * and a screen-space lookup would see only uncovered background. */
    size_t eye = quad->camera.node.slot;
    if (scene_set_position(&quad->scene, eye, vec_make(-0.2f, 0, 0)) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    pass.env.ambient = 0.3f;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || !renderer->temporal.used)
        return false;
    int current = game->candidate.pixels[CENTRE][0];
    int edge = game->candidate.pixels[EDGE + 6][0];
    if (!(original + TOLERANCE < edge && edge + TOLERANCE < current))
        return false;
    /* Double the depth while preserving projected coverage. Prior shading fits
     * the colour envelope at the silhouette but fails the depth comparison. */
    if (scene_set_position(&quad->scene, eye, vec_make(0, 0, 0)) != SCENE_OK ||
        scene_set_scale(&quad->scene, quad->surface, vec_make(2, 2, 2)) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    pass.env.ambient = 0.4f;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || !renderer->temporal.used)
        return false;
    const gpu_frame_t *out = &game->candidate;
    return out->pixels[CENTRE][0] > current + TOLERANCE &&
           abs(out->pixels[CENTRE][0] - out->pixels[EDGE][0]) <= TOLERANCE;
}

static bool temporal_reset(game_t *game, render_pass_t pass)
{
    renderer_t *renderer = &game->renderer;
    pass.reset_history = true;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return false;
    pass.reset_history = false;
    pass.samples = RENDER_MSAA_2X;
    if (render_draw(renderer, &pass) != RENDER_ERR_ARG || renderer->temporal.valid)
        return false;
    pass.samples = 0;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    pass.scene_percent = 49;
    if (render_draw(renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.scene_percent = 0;
    pass.temporal = false;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return false;
    return !renderer->temporal.valid && !renderer->scene_target.depth_texture &&
           !renderer->temporal.history[0].color && !renderer->temporal.history[1].color;
}

static bool temporal_silhouette(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    renderer_t *renderer = &game->renderer;
    /* Move the edge to 30.3 pixels so one of the four jitter phases covers
     * the next pixel. A fresh draw has no coverage at the pixel centre. */
    if (scene_set_scale(&quad->scene, quad->surface, vec_make(2.02f, 2, 2)) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK ||
        game->baseline.pixels[EDGE + 1][0] > TOLERANCE)
        return false;
    bool partial = false;
    for (size_t i = 0; i < 4; ++i) {
        if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK ||
            game->candidate.pixels[EDGE + 2][0] > TOLERANCE)
            return false;
        int edge = game->candidate.pixels[EDGE + 1][0];
        int inside = game->candidate.pixels[CENTRE][0];
        if (edge > TOLERANCE && edge + TOLERANCE < inside)
            partial = true;
    }
    /* A new camera at the same pose still starts an independent history. */
    size_t eye = NN_NONE;
    if (!partial || scene_add(&quad->scene, &eye, NN_NONE) != SCENE_OK ||
        scene_capture_ref(&quad->scene, &quad->camera.node, eye) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    return gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           !renderer->temporal.used;
}

static bool temporal_commands(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    renderer_t *renderer = &game->renderer;
    pass.commands = calloc(1, sizeof(*pass.commands));
    if (!pass.commands)
        return false;
    pass.temporal = false;
    bool replayed = render_draw(renderer, &pass) == RENDER_OK &&
                    render_draw(renderer, &pass) == RENDER_OK && pass.commands->replays == 1;
    pass.temporal = true;
    bool covered = replayed && temporal_silhouette(game, quad, pass) &&
                   pass.commands->replays == 1 && !renderer->queue.recording;
    free(pass.commands);
    return covered;
}

static bool temporal_resize(game_t *game, render_pass_t pass)
{
    renderer_t *renderer = &game->renderer;
    pass.scene_percent = 75;
    pass.env.clear_color = vec_make(0.5f, 0.5f, 0.5f);
    pass.fxaa = true;
    pass.post = &game->post;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    if (renderer->scene_target.width_px != 240 || renderer->scene_target.height_px != 135 ||
        renderer->temporal.history[0].width_px != GPU_WIDTH ||
        renderer->post_target.height_px != GPU_HEIGHT ||
        game->candidate.pixels[GPU_PIXELS - 1][0] < 180)
        return false;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || !renderer->temporal.used)
        return false;
    pass.scene_percent = 50;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used)
        return false;
    pass.width_px--;
    pass.height_px--;
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || renderer->temporal.used ||
        renderer->temporal.history[1].width_px != pass.width_px ||
        renderer->temporal.history[1].height_px != pass.height_px)
        return false;
    pass.temporal = false;
    pass.post = NULL;
    pass.fxaa = false;
    pass.samples = RENDER_MSAA_4X;
    return gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           renderer->scene_target.width_px == 160 && renderer->scene_target.height_px == 90 &&
           game->candidate.pixels[pass.width_px * pass.height_px - 1][0] >= 180;
}

static gpu_status_t temporal_scales(game_t *game, render_pass_t pass)
{
    if (!temporal_resize(game, pass)) {
        fprintf(stderr, "FAIL temporal resize\n");
        return GPU_ERR_PICTURE;
    }
    if (!temporal_daylight(game, pass)) {
        fprintf(stderr, "FAIL reduced daylight scene\n");
        return GPU_ERR_PICTURE;
    }
    if (!temporal_adaptive(&game->renderer, pass)) {
        fprintf(stderr, "FAIL adaptive draw sampling\n");
        return GPU_ERR_RENDER;
    }
    return GPU_OK;
}

static bool temporal_daylight(game_t *game, render_pass_t pass)
{
    /* Look above the quad. The projected zenith is brighter over the centre
     * than the side, so the probes exercise both axes of the sky ray. */
    const daylight_t day = {.direction = {0, 1, 0}, .colors = {.zenith = {1, 0, 0}}};
    pass.temporal = false;
    pass.daylight = &day;
    pass.env.sky_intensity = 1;
    if (gpu_read_pass(&game->renderer, &game->baseline, &pass) != GPU_OK)
        return false;
    pass.scene_percent = 50;
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    size_t centre = CENTRE + GPU_WIDTH * (GPU_HEIGHT / 4);
    size_t side = centre + GPU_WIDTH / 4;
    int bright = game->baseline.pixels[centre][0];
    int dim = game->baseline.pixels[side][0];
    return bright > dim + 10 &&
           abs(bright - game->candidate.pixels[centre][0]) <= TOLERANCE &&
           abs(dim - game->candidate.pixels[side][0]) <= TOLERANCE;
}

static bool temporal_adaptive(renderer_t *renderer, render_pass_t pass)
{
    quality_cfg_t cfg = {
        .level = QUALITY_BALANCED, .budget_ns = 16000000,
        .fallback_budget_ns = UINT64_MAX, .cadence_miss_percent = 75,
        .overload_percent = 75, .recovery_percent = 70,
        .scene_percent = {[QUALITY_LOW] = 50, [QUALITY_BALANCED] = 75, [QUALITY_HIGH] = 100}
    };
    quality_t policy;
    if (quality_init(&policy, cfg) != QUALITY_OK)
        return false;
    quality_sample(&policy, 1);
    if (render_draw_adaptive(renderer, &pass, &policy, false) != RENDER_OK ||
        renderer->scene_target.width_px != 240 || renderer->scene_target.height_px != 135 ||
        policy.work_count || policy.previous_draw_ns ||
        (renderer->timer.pending && !renderer->timer.discard_pending))
        return false;
    if (render_draw_adaptive(renderer, &pass, &policy, false) != RENDER_OK ||
        !policy.previous_draw_ns || policy.level != QUALITY_BALANCED || policy.cadence_count)
        return false;
    /* Seed a nonzero interval. UINT64_MAX prevents the long-gap rule from discarding it. */
    policy.previous_draw_ns = 1;
    if (render_draw_adaptive(renderer, &pass, &policy, false) != RENDER_OK ||
        policy.cadence_count != 1)
        return false;
    quality_sample(&policy, 1);
    if (render_draw_adaptive(renderer, &pass, &policy, true) != RENDER_OK ||
        policy.work_count || policy.previous_draw_ns || renderer->stats.gpu_supported)
        return false;
    pass.measure_stages = true;
    quality_sample(&policy, 1);
    if (render_draw_adaptive(renderer, &pass, &policy, false) != RENDER_OK ||
        !renderer->stats.stages_requested || policy.work_count || policy.previous_draw_ns)
        return false;
    pass.measure_stages = false;
    pass.reset_history = true;
    quality_sample(&policy, 1);
    return render_draw_adaptive(renderer, &pass, &policy, false) == RENDER_OK &&
           !renderer->temporal.used && !policy.previous_draw_ns && !policy.work_count;
}
