/* Match submissions with the fixture, actual uploads and delayed hardware samples. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"

enum { GPU_TRACE_FRAMES = 32, GPU_TRACE_BATCHES = RENDER_TRACE_DRAWS + 1 };

/* Compare identical pixels with tracing disabled and with no query support. */
static gpu_status_t gpu_trace_image(game_t *game);

/* Identify each kind of submitted draw in the shadowed fixture. */
static bool gpu_trace_ids(const game_t *game);

/* Stream more individual batches than the per-frame list holds. */
static gpu_status_t gpu_trace_stream(game_t *game);

/* Require per-program counts to include draws omitted from the bounded list. */
static bool gpu_trace_totals(const renderer_t *renderer);

/* Check a completed interval came from the earlier view and was recorded only once. */
static gpu_status_t gpu_trace_result(game_t *game, const render_trace_draw_t *expected);

/* Start a new reporting window. Reject any folded-in results from the previous one. */
static bool gpu_trace_reset(game_t *game);

gpu_status_t gpu_check_trace(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    if (game->trace_checks >= GPU_TRACE_FRAMES)
        return GPU_ERR_RUN;
    renderer_t *renderer = &game->renderer;
    render_trace_t *trace = &renderer->trace;
    if (game->trace_checks++ == 0) {
        gpu_status_t check = gpu_trace_image(game);
        if (check == GPU_OK)
            check = gpu_trace_stream(game);
        if (check != GPU_OK)
            return check;
        trace->cpu_only = false;
        if (gpu_draw_scene(game, GPU_STAGE_TIMES, 1) != GPU_OK ||
            !trace->count || renderer->trace_timer.probed)
            return GPU_ERR_PICTURE;
    }
    render_trace_draw_t expected = trace->pending;
    gpu_status_t status = gpu_draw_scene(game, expected.draw ? GPU_OFF : GPU_SHADOW, 1);
    if (status != GPU_OK || !render_device_is_ok())
        return GPU_ERR_RENDER;
    if (renderer->trace_timer.query) {
        if (!trace->completed.draw)
            return renderer->trace_timer.pending ? GPU_OK : GPU_ERR_PICTURE;
        status = gpu_trace_result(game, &expected);
        if (status != GPU_OK)
            return status;
    }
    if (!gpu_trace_reset(game))
        return GPU_ERR_PICTURE;
    trace->enabled = false;
    game->trace_done = true;
    printf("PASS draw trace identity, pixels and uploads\n");
    return GPU_OK;
}

static gpu_status_t gpu_trace_image(game_t *game)
{
    assert(game);
    renderer_t *renderer = &game->renderer;
    render_trace_t *trace = &renderer->trace;
    gpu_status_t status = gpu_capture(game, &game->baseline, GPU_SHADOW, 1);
    if (status != GPU_OK || trace->count || renderer->trace_timer.probed)
        return GPU_ERR_RENDER;
    trace->enabled = true;
    renderer->trace_timer.probed = true;
    status = gpu_capture(game, &game->candidate, GPU_SHADOW, 1);
    renderer->trace_timer = (render_timer_t){0};
    if (status != GPU_OK || memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return GPU_ERR_PICTURE;
    bool valid = !trace->worst_gpu.draw && !trace->completed.draw && trace->worst_submit.draw &&
                 trace->count == renderer->stats.draw_calls && gpu_trace_ids(game);
    return valid ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_trace_ids(const game_t *game)
{
    assert(game);
    const renderer_t *renderer = &game->renderer;
    const render_trace_t *trace = &renderer->trace;
    bool shadow = false;
    bool ground = false;
    bool output = false;
    for (size_t i = 0; i < trace->count; i++) {
        const render_trace_draw_t *draw = &trace->draws[i];
        if (draw->draw != i + 1 || draw->frame != trace->frame || !draw->program)
            return false;
        if (draw->kind == RENDER_TRACE_SHADOW && !nn_ref_is_none(draw->node))
            shadow = true;
        if (draw->kind == RENDER_TRACE_MESH && draw->node.slot == game->ground.slot &&
            draw->node.generation == game->ground.generation && draw->vao == game->ridge.vao &&
            draw->program == renderer->mesh_program)
            ground = true;
        if (draw->kind == RENDER_TRACE_POST && nn_ref_is_none(draw->node) &&
            draw->program == renderer->output.shader.program)
            output = true;
    }
    return shadow && ground && output;
}

static gpu_status_t gpu_trace_stream(game_t *game)
{
    assert(game);
    instance_t item = {.scale = 1, .tint = {1, 1, 1}};
    instance_cell_t cell = {.max_scale = 1, .count = 1};
    render_batch_t *batches = calloc(GPU_TRACE_BATCHES, sizeof(*batches));
    if (!batches)
        return GPU_ERR_ALLOC;
    for (size_t i = 0; i < GPU_TRACE_BATCHES; i++) {
        batches[i] = (render_batch_t){
            .instances = &item, .count = 1, .cells = &cell, .cell_count = 1,
            .mesh = game->ridge, .texture = game->white, .material = {.tint = {1, 1, 1}}
        };
    }
    render_pass_t pass = {
        .scene = &game->scene, .camera = &game->camera,
        .batches = batches, .batch_count = GPU_TRACE_BATCHES,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {.z = -1}, .ambient = 1, .exposure = 1}
    };
    game->renderer.trace.cpu_only = true;
    render_status_t drawn = render_draw(&game->renderer, &pass);
    free(batches);
    if (drawn != RENDER_OK || !render_device_is_ok())
        return GPU_ERR_RENDER;
    return gpu_trace_totals(&game->renderer) ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_trace_totals(const renderer_t *renderer)
{
    assert(renderer);
    const render_trace_t *trace = &renderer->trace;
    if (trace->count != RENDER_TRACE_DRAWS || !trace->omitted || renderer->trace_timer.probed ||
        trace->count + trace->omitted != renderer->stats.draw_calls ||
        trace->largest_stream.kind != RENDER_TRACE_INSTANCES ||
        trace->largest_stream.stream_bytes != sizeof(instance_t))
        return false;
    const render_instances_t *instances = &renderer->instances;
    uint32_t shader = trace->largest_stream.program;
    if (!shader || (shader != instances->general.shader.program &&
                    shader != instances->solid.shader.program &&
                    shader != instances->plain.shader.program))
        return false;
    for (size_t i = 0; i < trace->program_count; i++) {
        const render_trace_program_t *program = &trace->programs[i];
        if (program->program == shader)
            return program->draws == GPU_TRACE_BATCHES && !program->gpu_samples &&
                   program->stream_bytes == sizeof(instance_t) * GPU_TRACE_BATCHES &&
                   program->stream_bytes == renderer->stats.stream_bytes;
    }
    return false;
}

static gpu_status_t gpu_trace_result(game_t *game, const render_trace_draw_t *expected)
{
    assert(game && expected);
    const renderer_t *renderer = &game->renderer;
    const render_trace_t *trace = &renderer->trace;
    const render_trace_draw_t *actual = &trace->completed;
    if (expected->frame != actual->frame || actual->frame >= trace->frame ||
        expected->draw != actual->draw || expected->program != actual->program ||
        expected->node.generation != actual->node.generation || actual->gpu_ns !=
        renderer->trace_timer.last_ns || trace->pending.draw != actual->draw + 1)
        return GPU_ERR_PICTURE;
    uint64_t samples = 0;
    for (size_t i = 0; i < trace->program_count; i++)
        samples += trace->programs[i].gpu_samples;
    if (samples != 1 || gpu_draw_scene(game, GPU_TIMER, 1) != GPU_OK ||
        !renderer->trace_timer.discard_pending || trace->completed.draw ||
        gpu_draw_scene(game, GPU_OFF, 1) != GPU_OK || trace->completed.draw)
        return GPU_ERR_PICTURE;
    printf("PASS draw trace delayed GPU attribution, rotation and stale result rejection\n");
    return GPU_OK;
}

static bool gpu_trace_reset(game_t *game)
{
    assert(game);
    render_trace_t *trace = &game->renderer.trace;
    trace->reset = true;
    if (gpu_draw_scene(game, GPU_OFF, 1) != GPU_OK || trace->completed.draw ||
        trace->worst_gpu.draw || trace->largest_stream.draw ||
        trace->worst_submit.frame != trace->frame || trace->reset)
        return false;
    uint64_t draws = 0;
    for (size_t i = 0; i < trace->program_count; i++)
        draws += trace->programs[i].draws;
    return draws == game->renderer.stats.draw_calls;
}
