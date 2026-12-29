/* Exercises the public profiler around a measured draw, HUD submission and swap. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

#include "gpu.h"
#include "nn3d/host.h"

/* Two mesh textures, shadow map, probe fallback, two fullscreen inputs and an unbind. */
enum { GPU_STEADY_TEXTURE_BINDS = 7 };
static const hud_view_t GPU_VIEW = { .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT, .scale = 1 };
static const hud_rect_t GPU_PANEL = { .x = 1, .y = 1, .width = 210, .height = 45 };
static const hud_text_style_t GPU_TEXT = { .x = 4, .y = 3, .pixel_size = 1, .color = {1, 1, 1} };

/* Includes browser callback pacing in the interval between consecutive presentations. */
static gpu_status_t gpu_begin_frame(game_t *game);

/* Checks all counters on the shadowed scene and fullscreen pass at the measured size. */
static gpu_status_t gpu_measured_scene(game_t *game);

/* Draws the finished frame's statistics onto the next scene. */
static gpu_status_t gpu_show_overlay(game_t *game);

/* Reads a pixel inside the panel and the first white font cell from the top left. */
static gpu_status_t gpu_overlay_pixels(game_t *game);

gpu_status_t gpu_profile_frame(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    perf_t *perf = &game->perf;
    gpu_status_t status = gpu_begin_frame(game);
    if (status != GPU_OK)
        return status;
    if (perf_scope_begin(perf, PERF_RENDER, host_ticks_ns()) != PERF_OK)
        return GPU_ERR_RUN;
    status = gpu_measured_scene(game);
    if (status != GPU_OK)
        return status;
    perf_render_t draw = game->renderer.stats;
    status = gpu_show_overlay(game);
    if (status != GPU_OK)
        return status;
    if (perf_scope_end(perf, PERF_RENDER, host_ticks_ns()) != PERF_OK)
        return GPU_ERR_RUN;
    status = gpu_overlay_pixels(game);
    if (status != GPU_OK)
        return status;
    if (perf_scope_begin(perf, PERF_PRESENT, host_ticks_ns()) != PERF_OK)
        return GPU_ERR_RUN;
    window_swap(game->window);
    game->last_present_ns = host_ticks_ns();
    if (perf_scope_end(perf, PERF_PRESENT, game->last_present_ns) != PERF_OK ||
        perf_frame_end(perf, game->last_present_ns, 0, draw) != PERF_OK)
        return GPU_ERR_RUN;
    return GPU_OK;
}

static gpu_status_t gpu_begin_frame(game_t *game)
{
    assert(game != NULL);
    perf_t *perf = &game->perf;
    uint64_t now = host_ticks_ns();
    uint64_t start = perf->count > 0 ? game->last_present_ns : now;
    if (perf_frame_begin(perf, start) != PERF_OK ||
        perf_scope_begin(perf, PERF_PRESENT, start) != PERF_OK ||
        perf_scope_end(perf, PERF_PRESENT, now) != PERF_OK)
        return GPU_ERR_RUN;
    return GPU_OK;
}

static gpu_status_t gpu_measured_scene(game_t *game)
{
    assert(game != NULL);
    uint64_t binds = GPU_STEADY_TEXTURE_BINDS;
    if (game->renderer.post_target.width_px != GPU_WIDTH)
        binds++;
    if (game->renderer.scene_target.width_px != GPU_WIDTH)
        binds++;
    unsigned timing = game->perf.count < GPU_PROFILE_FRAMES / 2 ? GPU_TIMER : GPU_STAGE_TIMES;
    gpu_status_t status = gpu_draw_scene(game, GPU_SHADOW | GPU_POST | timing, 1);
    if (status != GPU_OK)
        return status;
    perf_render_t stats = game->renderer.stats;
    printf("Draws %" PRIu64 " triangles %" PRIu64 " program binds %" PRIu64
           " texture binds %" PRIu64 "\n", stats.draw_calls, stats.triangles,
           stats.program_binds, stats.texture_binds);
    /* Both meshes are drawn into shadow and scene, then output and game post. */
    if (stats.stages_requested != (timing == GPU_STAGE_TIMES))
        return GPU_ERR_PICTURE;
    if (stats.draw_calls != 6 || stats.triangles != 50 || stats.program_binds != 4 ||
        stats.texture_binds != binds || stats.hud_draws || stats.hud_bytes)
        return GPU_ERR_PICTURE;
    return GPU_OK;
}

static gpu_status_t gpu_show_overlay(game_t *game)
{
    assert(game != NULL);
    perf_summary_t summary = {0};
    if (perf_summarize(&game->perf, &summary) != PERF_OK)
        return GPU_ERR_RUN;
    if (summary.latest.render.gpu_available)
        printf("Overlay GPU %" PRIu64 " ns\n", summary.latest.render.gpu_ns);
    else
        printf("Overlay GPU n/a\n");
    hud_batch_t text = { .vertices = game->overlay_vertices, .capacity = GPU_OVERLAY_VERTICES };
    if (perf_build_overlay(&text, &summary, GPU_TEXT) != PERF_OK)
        return GPU_ERR_RUN;
    if (render_draw_hud_rect(&game->renderer, GPU_VIEW, GPU_PANEL, vec_zero()) != RENDER_OK)
        return GPU_ERR_RENDER;
    if (render_draw_hud_batch(&game->renderer, GPU_VIEW, &text, GPU_TEXT.color) != RENDER_OK)
        return GPU_ERR_RENDER;
    const perf_render_t *stats = &game->renderer.stats;
    if (stats->hud_draws != 2 ||
        stats->hud_bytes != (text.count + HUD_RECT_VERTICES) * sizeof(*text.vertices))
        return GPU_ERR_PICTURE;
    return GPU_OK;
}

static gpu_status_t gpu_overlay_pixels(game_t *game)
{
    assert(game != NULL);
    if (render_read_rgba((uint8_t *)game->candidate.pixels, GPU_WIDTH, GPU_HEIGHT) != RENDER_OK)
        return GPU_ERR_RENDER;
    const uint8_t *panel = game->candidate.pixels[(GPU_HEIGHT - 1 - 2) * GPU_WIDTH + 2];
    const uint8_t *letter = game->candidate.pixels[(GPU_HEIGHT - 1 - 3) * GPU_WIDTH + 4];
    for (size_t channel = 0; channel < GPU_RGB; channel++) {
        if (panel[channel] != 0 || letter[channel] != UINT8_MAX)
            return GPU_ERR_PICTURE;
    }
    printf("PASS overlay panel and text pixels\n");
    return GPU_OK;
}
