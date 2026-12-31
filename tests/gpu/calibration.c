/* Exercise both submission alternatives on real meshes and a changing HUD buffer size. */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "gpu.h"

/* Draw the frozen fixture, growing the HUD buffer and then reusing a smaller prefix. */
static bool gpu_calibration_draw(void *context);

/* Deliberately vary a single on-screen rectangle between reference and trial. */
static bool gpu_calibration_mismatch(void *context);

/* Compare direct and alternative submissions independently of any timing decision. */
static bool gpu_calibration_pixels(game_t *game);

gpu_status_t gpu_check_calibration(game_t *game)
{
    assert(game);
    renderer_t *renderer = &game->renderer;
    if (!gpu_calibration_pixels(game))
        return GPU_ERR_PICTURE;
    render_calibration_t frame = {
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .draw = gpu_calibration_mismatch, .context = game
    };
    calibration_report_t report;
    calibration_path_t path = render_calibrate(renderer, &frame, &report);
    if (path != CALIBRATION_DEFAULT || renderer->submission != path || report.matched_frames != 1)
        return GPU_ERR_PICTURE;
    frame.draw = gpu_calibration_draw;
    path = render_calibrate(renderer, &frame, &report);
    printf("Calibration matched %u/%d frames. Selected %d.\n",
           report.matched_frames, CALIBRATION_FRAMES, (int)path);
    if (renderer->submission != path || path != calibration_choose(&report))
        return GPU_ERR_RENDER;
    if (report.duration_ns < CALIBRATION_BUDGET_NS && report.matched_frames != CALIBRATION_FRAMES)
        return GPU_ERR_PICTURE;
    frame.width_px = INT32_MAX;
    if (render_calibrate(renderer, &frame, &report) != CALIBRATION_DEFAULT ||
        renderer->submission != CALIBRATION_DEFAULT || report.matched_frames != 0)
        return GPU_ERR_RENDER;
    return GPU_OK;
}

static bool gpu_calibration_draw(void *context)
{
    game_t *game = context;
    assert(game);
    renderer_t *renderer = &game->renderer;
    const hud_view_t view = {GPU_WIDTH, GPU_HEIGHT, 1};
    const hud_text_style_t style = {10, 20, 2, {1, 1, 1}};
    const hud_rect_t box = {10, 10, 20, 5};
    return gpu_draw_scene(game, GPU_SHADOW | GPU_POST, 1) == GPU_OK &&
           render_draw_hud_rect(renderer, view, box, (vec3_t){1, 0, 0}) == RENDER_OK &&
           render_draw_hud_text(renderer, view, "TEST", style) == RENDER_OK &&
           render_draw_hud_rect(renderer, view, box, (vec3_t){0, 1, 0}) == RENDER_OK;
}

static bool gpu_calibration_mismatch(void *context)
{
    game_t *game = context;
    assert(game);
    const hud_view_t view = {GPU_WIDTH, GPU_HEIGHT, 1};
    const hud_rect_t box = {0, 0, 1, 1};
    vec3_t color = {game->renderer.submission == CALIBRATION_DEFAULT ? 1 : 0, 0, 0};
    return render_draw_hud_rect(&game->renderer, view, box, color) == RENDER_OK;
}

static bool gpu_calibration_pixels(game_t *game)
{
    assert(game);
    renderer_t *renderer = &game->renderer;
    for (calibration_path_t path = CALIBRATION_DEFAULT; path < CALIBRATION_PATHS; path++) {
        renderer->submission = path;
        renderer->submission_used = false;
        gpu_frame_t *frame = path == CALIBRATION_DEFAULT ? &game->baseline : &game->candidate;
        if (!gpu_calibration_draw(game) ||
            render_read_rgba(frame->pixels[0], GPU_WIDTH, GPU_HEIGHT) != RENDER_OK ||
            !render_device_is_ok())
            return false;
        if (path != CALIBRATION_DEFAULT &&
            (!renderer->submission_used || memcmp(frame, &game->baseline, sizeof(*frame)) != 0))
            return false;
    }
    return true;
}
