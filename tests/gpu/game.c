/* Owns the fixture for one frame of the engine's normal game lifecycle. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"

/* Advance the borrowed fixture's GPU timer check. Report a failed phase to the host. */
static game_status_t gpu_timer_frame(game_t *game);

/* Runs the regression checks once before showing the overlay. */
static game_status_t gpu_regression_checks(game_t *game);

/* Maps the optional native golden operation into the zeroed game's options. */
static gpu_status_t gpu_parse_options(game_t *game, int argc, char **argv);

game_status_t game_create(game_t **out_game, int argc, char **argv)
{
    if (out_game == NULL)
        return GAME_ERR;
    game_t *game = calloc(1, sizeof(*game));
    *out_game = game; /* The host calls game_destroy even on initialization failure. */
    if (game == NULL)
        return GAME_ERR;
    gpu_status_t status = gpu_parse_options(game, argc, argv);
    if (status == GPU_OK)
        status = gpu_fixture_init(game);
    if (status == GPU_OK)
        status = gpu_check_prepare();
    if (status == GPU_OK)
        status = gpu_check_reload(game);
    if (status != GPU_OK) {
        fprintf(stderr, "FAIL fixture (status %d) %s\n", status, window_last_error());
        return GAME_ERR;
    }
    if (perf_init(&game->perf, GPU_PROFILE_FRAMES, 2) != PERF_OK)
        return GAME_ERR;
    printf("Renderer %s\n", render_device_name());
    return GAME_OK;
}

input_t *game_input(game_t *game)
{
    (void)game;
    return NULL;
}

game_status_t game_frame(game_t *game)
{
    if (game == NULL)
        return GAME_ERR;
    if (game->timer_check != GPU_TIMER_CHECK_DONE)
        return gpu_timer_frame(game);
#ifdef NN3D_DRAW_TRACE
    if (!game->trace_done) {
        gpu_status_t check = gpu_check_trace(game);
        if (check != GPU_OK)
            fprintf(stderr, "FAIL draw trace (step %zu, status %d)\n", game->trace_checks, check);
        return check == GPU_OK ? GAME_OK : GAME_ERR;
    }
#endif
    if (!game->shader_checked) {
        gpu_status_t status = gpu_check_post_job(game);
        if (status != GPU_OK) {
            fprintf(stderr, "FAIL submitted effect (status %d)\n", status);
            return GAME_ERR;
        }
        return GAME_OK;
    }
    if (!game->field_done) {
        gpu_status_t field = gpu_check_field(game);
        if (field != GPU_OK)
            fprintf(stderr, "FAIL grass field (status %d)\n", field);
        return field == GPU_OK ? GAME_OK : GAME_ERR;
    }
    if (game->perf.count == 0 && gpu_regression_checks(game) != GAME_OK)
        return GAME_ERR;
    gpu_status_t status = gpu_profile_frame(game);
    if (status != GPU_OK) {
        fprintf(stderr, "FAIL profile frame (status %d)\n", status);
        return GAME_ERR;
    }
    if (game->perf.count < GPU_PROFILE_FRAMES)
        return GAME_OK;
    printf("PASS renderer checks\n");
    return GAME_DONE;
}

void game_destroy(game_t *game)
{
    gpu_field_deinit(game);
    gpu_fixture_deinit(game);
    free(game);
}

static game_status_t gpu_timer_frame(game_t *game)
{
    assert(game && game->timer_check != GPU_TIMER_CHECK_DONE);
    gpu_status_t timer = gpu_check_timer(game);
    if (timer != GPU_OK) {
        fprintf(stderr, "FAIL GPU timer flags (phase %d, status %d)\n",
                game->timer_check, timer);
        return GAME_ERR;
    }
    return GAME_OK;
}

static game_status_t gpu_regression_checks(game_t *game)
{
    assert(game != NULL);
    gpu_status_t switches = gpu_check_switches(game);
    gpu_status_t queue = gpu_check_queue(game);
    gpu_status_t instances = gpu_check_instances(game);
    gpu_status_t planar = gpu_check_planar(game);
    gpu_status_t temporal = gpu_check_temporal(game);
    if (temporal != GPU_OK)
        fprintf(stderr, "FAIL temporal resolution (status %d)\n", temporal);
    bool checks = temporal == GPU_OK && switches == GPU_OK && queue == GPU_OK &&
                  instances == GPU_OK && planar == GPU_OK;
    if (gpu_check_particles(game) != GPU_OK) {
        fputs("FAIL GPU particles\n", stderr);
        checks = false;
    }
    if (planar != GPU_OK)
        fprintf(stderr, "FAIL planar reflection (status %d)\n", planar);
#ifndef __EMSCRIPTEN__
    gpu_status_t stream = gpu_check_stream();
    if (stream != GPU_OK) {
        fprintf(stderr, "FAIL mesh streaming (status %d)\n", stream);
        checks = false;
    }
#endif
    if (gpu_check_calibration(game) != GPU_OK) {
        fputs("FAIL submission calibration\n", stderr);
        checks = false;
    }
    if (game->write_golden && !checks) {
        fprintf(stderr, "FAIL refusing to record a scene with failed renderer checks\n");
        return GAME_ERR;
    }
    gpu_status_t golden = gpu_check_golden(game);
    bool passed = checks && golden == GPU_OK;
    printf("%s scene checks (switches %d, queue %d, instances %d, golden %d)\n",
           passed ? "PASS" : "FAIL", switches, queue, instances, golden);
    return passed ? GAME_OK : GAME_ERR;
}

static gpu_status_t gpu_parse_options(game_t *game, int argc, char **argv)
{
    assert(game != NULL);
    if (argc <= 1)
        return GPU_OK;
    if (argc != 2 || argv == NULL)
        return GPU_ERR_ARG;
    game->strict = strcmp(argv[1], "--strict") == 0;
    game->write_golden = strcmp(argv[1], "--write-golden") == 0;
    if (game->strict || game->write_golden)
        return GPU_OK;
    fprintf(stderr, "Usage: nn3d_gpu_test [--strict|--write-golden]\n");
    return GPU_ERR_ARG;
}
