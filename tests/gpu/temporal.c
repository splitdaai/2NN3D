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
    PIXELS_PER_UNIT = GPU_HEIGHT / 6,
    EDGE = CENTRE + PIXELS_PER_UNIT - 1,
    EDGE_ROWS = 16,
    SETTLE_FRAMES = 16,
    RAIL_FRAMES = 2 * SETTLE_FRAMES,
    RAIL_MAX_RANGE = 20,
    TOLERANCE = 2
};

/* Exercise both sampling modes and compare edge coverage in the borrowed fixture. */
static bool temporal_modes(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Step the simulation clock with a fixed camera and a fixed row anchor. */
static bool temporal_row(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* A moving instance must clear its old pixels even when every scene node is still. */
static bool temporal_batch(game_t *game, const gpu_quad_t *quad, render_pass_t pass);

/* Fail if the borrowed quad keeps the long stationary filter in motion. */
static bool temporal_filter(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Read the borrowed quad's translated edge into out_edge. Fail on setup or draw errors. */
static bool temporal_moved_edge(game_t *game, uint8_t *out_edge, gpu_quad_t *quad,
                                render_pass_t pass);

/* Fail if the borrowed quad flickers or disappears at subpixel width. */
static bool temporal_rail(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Check the borrowed rail's vacated pixels, restoring its visibility on success. */
static bool temporal_vacate(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Warm up from a fresh baseline in the borrowed game. Fail on draw or history errors. */
static bool temporal_settle(game_t *game, render_pass_t pass, bool cut);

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

/* Use a second scene with identical camera identifiers to check history ownership. */
static bool temporal_continuity(game_t *game, const gpu_quad_t *source, render_pass_t pass);

/* A hidden frame or a replacement mesh must reject even a matching depth sample. */
static bool temporal_interrupt(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Draw red lines after motion to ensure the pass restored the scene framebuffer. */
static bool temporal_lines(game_t *game, gpu_quad_t *quad, render_pass_t pass, size_t cover);

/* Require the full current shade at the right edge of the translated quad. */
static bool temporal_fresh_edge(game_t *game, render_pass_t pass, size_t edge);

/* Compare a tilted surface with a view that tracks its translation exactly. */
static bool temporal_track(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Cutouts and skins must not submit a rigid velocity draw when moved. */
static bool temporal_exclusions(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Move a visible surface without changing its submission count. */
static bool temporal_camera_only(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Upload a screen-centred triangle controlled by a single joint. */
static bool temporal_upload_skin(mesh_t *out);

/* A modest illumination change allows edge reuse but flat interiors clamp immediately. */
static bool temporal_edge(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Subpixel coverage can accumulate at a silhouette without contaminating open sky. */
static bool temporal_silhouette(game_t *game, gpu_quad_t *quad, render_pass_t pass);

/* Replay a stationary queue through all four jitter phases and retain edge coverage. */
static gpu_status_t temporal_replay(game_t *game, gpu_quad_t *quad, render_pass_t pass);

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
    if (status == GPU_OK && !temporal_modes(game, quad, pass)) {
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
    if (status == GPU_OK && !temporal_silhouette(game, quad, pass)) {
        fprintf(stderr, "FAIL temporal silhouette coverage\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK)
        status = temporal_replay(game, quad, pass);
    if (status == GPU_OK)
        status = temporal_scales(game, pass);
    if (status == GPU_OK)
        puts("PASS temporal blend, rejection, reset and dynamic scene scale");
    mesh_deinit(&quad->mesh);
    free(quad);
    return status;
}

static bool temporal_modes(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad);
    pass.supersample = true;
    pass.temporal = false;
    if (render_prepare(&game->renderer, &pass) != RENDER_ERR_ARG ||
        render_draw(&game->renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.temporal = true;
    if (!temporal_motion(game, quad, pass) || !temporal_filter(game, quad, pass) ||
        !temporal_rail(game, quad, pass) || !temporal_batch(game, quad, pass) ||
        !temporal_row(game, quad, pass))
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
    pass.supersample = false;
    return improved < 0.065f && improved < 0.8f * original && temporal_motion(game, quad, pass);
}

static bool temporal_row(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    static const scene_detail_t row = {
        .repeat = {.step_m = {3, 0, 0}, .excursion_m = {0, 1, 0}, .speed_rad_s = 1, .count = 2}
    };
    assert(game && quad && pass.supersample);
    scene_t *scene = &quad->scene;
    if (scene_set_detail(scene, quad->surface, &row) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.motion_vectors = true;
    pass.time_s = 0;
    /* The copy rises one unit. Probe the middle of each strip that changes hands. */
    const size_t stride = PIXELS_PER_UNIT * GPU_WIDTH;
    const size_t vacated = CENTRE + 3 * PIXELS_PER_UNIT - stride / 2;
    const size_t arrived = vacated + 2 * stride;
    if (!temporal_settle(game, pass, true) ||
        game->baseline.pixels[vacated][0] <= TOLERANCE ||
        game->baseline.pixels[arrived][0] > TOLERANCE)
        return false;
    pass.time_s = MAT_PI / 2;
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    printf("Moving row: vacated red %d\n", game->candidate.pixels[vacated][0]);
    if (game->candidate.pixels[vacated][0] > TOLERANCE ||
        game->candidate.pixels[arrived][0] <= TOLERANCE ||
        scene_set_detail(scene, quad->surface, NULL) != SCENE_OK)
        return false;
    scene_update(scene);
    return true;
}

static bool temporal_batch(game_t *game, const gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && pass.supersample);
    const size_t offset = 2 * PIXELS_PER_UNIT;
    instance_t item = {.position = {.x = 2}, .tint = {1, 1, 1}, .scale = 1};
    instance_cell_t cell = {.centre = item.position, .max_scale = 1, .count = 1};
    render_batch_t batch = {
        .mesh = quad->mesh, .texture = game->white, .material = scene_material_default(),
        .instances = &item, .count = 1, .cells = &cell, .cell_count = 1
    };
    pass.motion_vectors = true;
    pass.batches = &batch;
    pass.batch_count = 1;
    if (!temporal_settle(game, pass, true) ||
        game->baseline.pixels[CENTRE + offset][0] <= TOLERANCE)
        return false;
    item.position.x = -item.position.x;
    cell.centre = item.position;
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    printf("Moving batch: vacated red %d\n", game->candidate.pixels[CENTRE + offset][0]);
    return game->candidate.pixels[CENTRE + offset][0] <= TOLERANCE &&
           game->candidate.pixels[CENTRE - offset][0] > TOLERANCE;
}

static bool temporal_filter(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && pass.supersample);
    pass.motion_vectors = true;
    uint8_t supersampled = 0;
    if (!temporal_moved_edge(game, &supersampled, quad, pass))
        return false;
    pass.supersample = false;
    uint8_t ordinary = 0;
    if (!temporal_moved_edge(game, &ordinary, quad, pass))
        return false;
    printf("Moving edge: four %d, sixteen %d\n", ordinary, supersampled);
    int32_t old = game->baseline.pixels[EDGE][0];
    int32_t current = game->candidate.pixels[CENTRE][0];
    return old + TOLERANCE < ordinary && ordinary + TOLERANCE < current &&
           abs(supersampled - ordinary) <= TOLERANCE;
}

static bool temporal_moved_edge(game_t *game, uint8_t *out_edge, gpu_quad_t *quad,
                                render_pass_t pass)
{
    assert(game && out_edge && quad && pass.motion_vectors);
    scene_t *scene = &quad->scene;
    if (!temporal_settle(game, pass, true) ||
        scene_set_position(scene, quad->surface, vec_make(0.2f, 0, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.env.ambient = 0.3f;
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        !game->renderer.temporal.used)
        return false;
    if (scene_set_position(scene, quad->surface, vec_zero()) != SCENE_OK)
        return false;
    scene_update(scene);
    *out_edge = game->candidate.pixels[EDGE + 6][0];
    return true;
}

static bool temporal_rail(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && pass.supersample);
    /* Cover [1/16, 7/16] of one column. The centred sample misses, as do ten
     * phases in which all four neighbours also see only sky. */
    float pixel = 1.0f / (float)PIXELS_PER_UNIT;
    scene_t *scene = &quad->scene;
    if (scene_set_position(scene, quad->surface, vec_make(0.25f * pixel, 0, 0)) != SCENE_OK ||
        scene_set_scale(scene, quad->surface, vec_make(0.1875f * pixel, 1, 1)) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.motion_vectors = true;
    if (!temporal_settle(game, pass, true) || game->baseline.pixels[CENTRE][0] > TOLERANCE)
        return false;
    int32_t dim = UINT8_MAX;
    int32_t bright = 0;
    for (size_t i = 0; i < RAIL_FRAMES; ++i) {
        if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
            !game->renderer.temporal.used || game->candidate.pixels[CENTRE - 1][0] > TOLERANCE ||
            game->candidate.pixels[CENTRE + 1][0] > TOLERANCE)
            return false;
        int32_t red = game->candidate.pixels[CENTRE][0];
        dim = red < dim ? red : dim;
        bright = red > bright ? red : bright;
    }
    printf("Still rail: red %d to %d over %d frames\n", dim, bright, RAIL_FRAMES);
    if (!temporal_vacate(game, quad, pass))
        return false;
    if (scene_set_position(scene, quad->surface, vec_zero()) != SCENE_OK ||
        scene_set_scale(scene, quad->surface, vec_make(1, 1, 1)) != SCENE_OK)
        return false;
    scene_update(scene);
    return bright - dim <= RAIL_MAX_RANGE &&
           color_srgb_to_linear((float)dim / UINT8_MAX) > 0.2f * pass.env.ambient &&
           color_srgb_to_linear((float)bright / UINT8_MAX) < 0.55f * pass.env.ambient;
}

static bool temporal_vacate(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && pass.motion_vectors && pass.supersample);
    scene_t *scene = &quad->scene;
    const size_t shift = 4;
    float x = ((float)shift + 0.25f) / (float)PIXELS_PER_UNIT;
    if (scene_set_position(scene, quad->surface, vec_make(x, 0, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        game->candidate.pixels[CENTRE][0] > TOLERANCE)
        return false;
    /* Let the shifted rail settle without a cut. Hiding it produces no velocity draw. */
    for (size_t i = 0; i < SETTLE_FRAMES; ++i) {
        if (render_draw(&game->renderer, &pass) != RENDER_OK)
            return false;
    }
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        game->candidate.pixels[CENTRE + shift][0] <= TOLERANCE ||
        scene_set_visible(scene, quad->surface, false) != SCENE_OK)
        return false;
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        game->candidate.pixels[CENTRE + shift][0] > TOLERANCE)
        return false;
    return scene_set_visible(scene, quad->surface, true) == SCENE_OK;
}

static bool temporal_settle(game_t *game, render_pass_t pass, bool cut)
{
    assert(game && pass.temporal && !pass.reset_history);
    renderer_t *renderer = &game->renderer;
    render_pass_t first = pass;
    first.reset_history = cut;
    if (gpu_read_pass(renderer, &game->baseline, &first) != GPU_OK || renderer->temporal.used)
        return false;
    for (size_t i = 0; i < SETTLE_FRAMES; ++i) {
        if (render_draw(renderer, &pass) != RENDER_OK || !renderer->temporal.used)
            return false;
    }
    return true;
}

static bool temporal_cycle(game_t *game, float *out_error, render_pass_t pass)
{
    assert(game && out_error && pass.temporal);
    renderer_t *renderer = &game->renderer;
    if (!temporal_settle(game, pass, false))
        return false;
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
    return temporal_replace(game, quad, pass) && temporal_motion_lifetime(game, pass) &&
           temporal_continuity(game, quad, pass);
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

static bool temporal_continuity(game_t *game, const gpu_quad_t *source, render_pass_t pass)
{
    assert(game && source && pass.motion_vectors);
    gpu_quad_t *quad = calloc(1, sizeof(*quad));
    if (!quad)
        return false;
    quad->surface = source->surface;
    quad->camera = source->camera;
    if (scene_interpolate(&source->scene, &quad->scene, 1) != SCENE_OK ||
        gpu_quad_upload(&quad->mesh, vec_make(1, 1, -3), false, false) != GPU_OK) {
        free(quad);
        return false;
    }
    pass.scene = &quad->scene;
    pass.camera = &quad->camera;
    pass.env.ambient = 0.2f;
    bool ok = false;
    if (render_draw(&game->renderer, &pass) != RENDER_OK || game->renderer.temporal.used)
        fprintf(stderr, "FAIL motion history crossed presentation scenes\n");
    else if (!temporal_interrupt(game, quad, pass))
        fprintf(stderr, "FAIL motion visibility, mesh change or collider lines\n");
    else if (!temporal_track(game, quad, pass))
        fprintf(stderr, "FAIL motion tracking a tilted surface\n");
    else if (!temporal_exclusions(game, quad, pass))
        fprintf(stderr, "FAIL motion on cutout or skinned geometry\n");
    else
        ok = true;
    mesh_deinit(&quad->mesh);
    free(quad);
    return ok;
}

static bool temporal_interrupt(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && quad->mesh.vao);
    scene_t *scene = &quad->scene;
    size_t slot = quad->surface;
    size_t cover = NN_NONE;
    /* Keep the previous depth occupied. Empty sky would reject even a stale pose. */
    if (scene_add(scene, &cover, NN_NONE) != SCENE_OK ||
        scene_set_drawable(scene, cover, quad->mesh, game->white) != SCENE_OK ||
        scene_set_visible(scene, slot, false) != SCENE_OK)
        return false;
    scene_update(scene);
    if (render_draw(&game->renderer, &pass) != RENDER_OK || !game->renderer.temporal.used)
        return false;
    if (scene_set_visible(scene, cover, false) != SCENE_OK ||
        scene_set_visible(scene, slot, true) != SCENE_OK ||
        scene_set_position(scene, slot, vec_make(0.2f, 0, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.env.ambient = 0.3f;
    if (!temporal_fresh_edge(game, pass, EDGE + 6))
        return false;
    if (scene_set_drawable(scene, slot, quad->mesh, game->white) != SCENE_OK ||
        scene_set_position(scene, slot, vec_zero()) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.env.ambient = 0.4f;
    return temporal_fresh_edge(game, pass, EDGE) && temporal_lines(game, quad, pass, cover);
}

static bool temporal_lines(game_t *game, gpu_quad_t *quad, render_pass_t pass, size_t cover)
{
    assert(game && quad);
    scene_t *scene = &quad->scene;
    if (scene_set_position(scene, cover, vec_make(2, 0, -3)) != SCENE_OK ||
        scene_set_position(scene, quad->surface, vec_make(0.2f, 0, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    physics_world_t *world = calloc(1, sizeof(*world));
    if (!world)
        return false;
    size_t body = NN_NONE;
    physics_desc_t sphere = {.node = cover, .shape = PHYSICS_SHAPE_SPHERE, .radius_m = 0.5f};
    pass.physics = world;
    pass.draw_colliders = true;
    pass.env.line_color = vec_make(1, 0, 0);
    bool ok = physics_init(world, scene) == PHYSICS_OK &&
              physics_add(world, &body, sphere) == PHYSICS_OK &&
              gpu_read_pass(&game->renderer, &game->candidate, &pass) == GPU_OK;
    free(world);
    if (!ok || !game->renderer.temporal.used)
        return false;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        const uint8_t *pixel = game->candidate.pixels[i];
        if (pixel[0] > pixel[1] + TOLERANCE && pixel[0] > pixel[2] + TOLERANCE)
            return true;
    }
    return false;
}

static bool temporal_fresh_edge(game_t *game, render_pass_t pass, size_t edge)
{
    assert(game && edge < GPU_PIXELS);
    if (gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        !game->renderer.temporal.used)
        return false;
    int centre = game->candidate.pixels[CENTRE][0];
    return centre > TOLERANCE && abs(game->candidate.pixels[edge][0] - centre) <= TOLERANCE;
}

static bool temporal_track(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad);
    scene_t *scene = &quad->scene;
    renderer_t *renderer = &game->renderer;
    /* This tilt exposes depth differences between the two vertex programs on Metal. */
    vec3_t tilt = vec_make(0.287f, -0.07f, 0.14f);
    if (scene_set_position(scene, quad->surface, vec_zero()) != SCENE_OK ||
        scene_set_euler(scene, quad->surface, tilt) != SCENE_OK)
        return false;
    scene_update(scene);
    render_pass_t first = pass;
    first.reset_history = true;
    pass.env.ambient = 0.3f;
    if (render_draw(renderer, &first) != RENDER_OK ||
        gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK || !renderer->temporal.used ||
        gpu_read_pass(renderer, &game->candidate, &first) != GPU_OK)
        return false;
    int old = game->candidate.pixels[CENTRE][0];
    int current = game->baseline.pixels[CENTRE][0];
    /* The same displacement leaves projected coverage and depth unchanged. */
    vec3_t delta = vec_make(0, 0, 1);
    if (scene_set_position(scene, quad->camera.node.slot, delta) != SCENE_OK ||
        scene_set_position(scene, quad->surface, delta) != SCENE_OK)
        return false;
    scene_update(scene);
    if (gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK || !renderer->temporal.used)
        return false;
    size_t blended = 0;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        int reference = game->baseline.pixels[i][0];
        if (reference <= old + TOLERANCE || reference + TOLERANCE >= current)
            continue;
        if (abs(game->candidate.pixels[i][0] - reference) > TOLERANCE)
            return false;
        ++blended;
    }
    return blended > 0;
}

static bool temporal_exclusions(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad);
    scene_t *scene = &quad->scene;
    size_t slot = quad->surface;
    scene_material_t mask = {.tint = {1, 1, 1}, .blend = SCENE_CUTOUT, .cutoff = 0.5f};
    if (scene_set_position(scene, quad->camera.node.slot, vec_zero()) != SCENE_OK ||
        scene_set_euler(scene, slot, vec_zero()) != SCENE_OK ||
        scene_set_material(scene, slot, mask) != SCENE_OK ||
        !temporal_camera_only(game, quad, pass))
        return false;
    mesh_t mesh = mesh_empty();
    mat4_t joint = mat_identity();
    render_skin_t skin = {.matrices = &joint, .count = 1};
    pass.skins = &skin;
    pass.skin_count = 1;
    bool ok = temporal_upload_skin(&mesh) &&
              scene_set_drawable(scene, slot, mesh, game->white) == SCENE_OK &&
              scene_set_material(scene, slot, scene_material_default()) == SCENE_OK &&
              scene_capture_ref(scene, &skin.node, slot) == SCENE_OK &&
              temporal_camera_only(game, quad, pass);
    mesh_deinit(&mesh);
    return ok;
}

static bool temporal_camera_only(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && pass.motion_vectors);
    scene_t *scene = &quad->scene;
    renderer_t *renderer = &game->renderer;
    if (scene_set_position(scene, quad->surface, vec_zero()) != SCENE_OK)
        return false;
    scene_update(scene);
    pass.reset_history = true;
    if (render_draw(renderer, &pass) != RENDER_OK)
        return false;
    uint64_t still = renderer->stats.draw_calls;
    pass.reset_history = false;
    if (scene_set_position(scene, quad->surface, vec_make(0.2f, 0, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    return gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           renderer->temporal.used && renderer->stats.draw_calls == still &&
           game->candidate.pixels[CENTRE][0] > TOLERANCE;
}

static bool temporal_upload_skin(mesh_t *out)
{
    assert(out);
    mesh_vertex_t vertices[] = {
        {.px = -1, .py = -1, .pz = -3, .nz = 1},
        {.px = 1, .py = -1, .pz = -3, .nz = 1},
        {.py = 1, .pz = -3, .nz = 1}
    };
    uint32_t indices[] = {0, 1, 2};
    anim_weights_t weights[] = {{.weights = {1}}, {.weights = {1}}, {.weights = {1}}};
    mesh_cpu_t cpu = {
        .vertices = vertices, .vertex_count = MESH_TRIANGLE_CORNERS,
        .indices = indices, .index_count = MESH_TRIANGLE_CORNERS
    };
    return mesh_upload_skin(out, &cpu, weights, 1) == MESH_OK;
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
    pass.reset_history = false;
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

static gpu_status_t temporal_replay(game_t *game, gpu_quad_t *quad, render_pass_t pass)
{
    assert(game && quad && !pass.commands);
    pass.commands = calloc(1, sizeof(*pass.commands));
    pass.reset_history = true;
    bool ok = pass.commands && temporal_silhouette(game, quad, pass) && pass.commands->replays == 4;
    free(pass.commands);
    if (!ok) {
        fprintf(stderr, "FAIL temporal silhouette during command replay\n");
        return GPU_ERR_PICTURE;
    }
    return GPU_OK;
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
