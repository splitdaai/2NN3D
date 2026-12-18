/* Exercises timer query state across actual renderer draws and host callbacks. */

#include <assert.h>
#include <stdio.h>

#include "gpu.h"

enum { GPU_TIMER_CHECK_FRAME_LIMIT = 32 };

/* Captures a small frame on the borrowed fixture to submit the work for polling.
 * Returns GPU_ERR_PICTURE if the timer flags disagree with the query state. */
static gpu_status_t gpu_capture_timer(game_t *game, unsigned effects);

/* Starts the check on the borrowed fixture before any timing query has been allocated.
 * Verifies disabled support before probing the device, or propagates capture errors. */
static gpu_status_t gpu_start_timer_check(game_t *game);

/* Checks a newly collected result on the borrowed fixture before inserting an untimed
 * draw. Returns GPU_ERR_PICTURE when freshness or discard tracking disagrees. */
static gpu_status_t gpu_discard_timer_query(game_t *game);

/* Verifies that the pending interval on the borrowed fixture is consumed without being
 * published as fresh. Returns GPU_ERR_PICTURE if the old sample is marked fresh. */
static gpu_status_t gpu_check_discarded_query(game_t *game);

gpu_status_t gpu_check_timer(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    if (game->timer_check_frames >= GPU_TIMER_CHECK_FRAME_LIMIT)
        return GPU_ERR_RUN;
    game->timer_check_frames++;
    if (game->timer_check == GPU_TIMER_CHECK_START)
        return gpu_start_timer_check(game);
    if (game->timer_check == GPU_TIMER_CHECK_DONE)
        return GPU_OK;
    gpu_status_t status = gpu_capture_timer(game, GPU_TIMER);
    if (status != GPU_OK)
        return status;
    if (game->timer_check == GPU_TIMER_CHECK_FRESH)
        return gpu_discard_timer_query(game);
    return gpu_check_discarded_query(game);
}

static gpu_status_t gpu_capture_timer(game_t *game, unsigned effects)
{
    assert(game != NULL && (effects == GPU_TIMER || effects == GPU_OFF));
    gpu_status_t status = gpu_capture(game, &game->candidate, effects, GPU_HALF_SIZE_DIVISOR);
    if (status != GPU_OK)
        return status;
    if (!render_device_is_ok())
        return GPU_ERR_RENDER;
    const renderer_t *renderer = &game->renderer;
    const perf_render_t *stats = &renderer->stats;
    bool supported = effects == GPU_TIMER && renderer->timer.query != 0;
    bool valid = stats->gpu_supported == supported &&
                 (!stats->gpu_fresh || stats->gpu_available) &&
                 (supported || !stats->gpu_available);
    return valid ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_start_timer_check(game_t *game)
{
    assert(game != NULL && game->timer_check == GPU_TIMER_CHECK_START);
    renderer_t *renderer = &game->renderer;
    assert(!renderer->timer.probed);
    /* Exercise a probed device with no timer, even on drivers with query support. */
    renderer->timer.probed = true;
    gpu_status_t status = gpu_capture_timer(game, GPU_TIMER);
    renderer->timer = (render_timer_t){0};
    if (status != GPU_OK)
        return status;
    printf("PASS GPU timer flags without query support\n");
    status = gpu_capture_timer(game, GPU_TIMER);
    if (status != GPU_OK)
        return status;
    if (renderer->stats.gpu_available)
        return GPU_ERR_PICTURE;
    game->timer_check = renderer->stats.gpu_supported
        ? GPU_TIMER_CHECK_FRESH : GPU_TIMER_CHECK_DONE;
    return GPU_OK;
}

static gpu_status_t gpu_discard_timer_query(game_t *game)
{
    assert(game != NULL && game->timer_check == GPU_TIMER_CHECK_FRESH);
    const renderer_t *renderer = &game->renderer;
    if (!renderer->stats.gpu_fresh)
        return renderer->stats.gpu_available ? GPU_ERR_PICTURE : GPU_OK;
    printf("PASS GPU timer fresh result is available\n");
    if (!renderer->timer.pending)
        return GPU_ERR_PICTURE;
    gpu_status_t status = gpu_capture_timer(game, GPU_OFF);
    if (status != GPU_OK)
        return status;
    if (!renderer->timer.discard_pending)
        return GPU_ERR_PICTURE;
    game->timer_check = GPU_TIMER_CHECK_DISCARD;
    return GPU_OK;
}

static gpu_status_t gpu_check_discarded_query(game_t *game)
{
    assert(game != NULL && game->timer_check == GPU_TIMER_CHECK_DISCARD);
    const renderer_t *renderer = &game->renderer;
    if (renderer->stats.gpu_fresh)
        return GPU_ERR_PICTURE;
    if (renderer->timer.discard_pending)
        return GPU_OK;
    printf("PASS GPU timer discards the result after an untimed draw\n");
    game->timer_check = GPU_TIMER_CHECK_DONE;
    return GPU_OK;
}
