#ifndef NN_RUNNER_H
#define NN_RUNNER_H

#include "nn3d/game.h"
#include "nn3d/perf.h"
#include "nn3d/replay.h"
#include "nn3d/window.h"

typedef enum {
    RUNNER_OK = 0,
    RUNNER_ERR_ARG,
    RUNNER_ERR_CONFIG,
    RUNNER_ERR_INVENTORY,
    RUNNER_ERR_ASSET,
    RUNNER_ERR_DUPLICATE_ASSET,
    RUNNER_ERR_ALLOC,
    RUNNER_ERR_FIXTURE,
    RUNNER_ERR_WINDOW,
    RUNNER_ERR_RESIZE,
    RUNNER_ERR_MAP,
    RUNNER_ERR_STEP,
    RUNNER_ERR_DRAW,
    RUNNER_ERR_HASH,
    RUNNER_ERR_CAPTURE,
    RUNNER_ERR_OUTPUT
} runner_status_t;

/* Optional native nn3d_main replay adapter. The engine consumes
 * --nn3d-replay FILE CAPTURE.ppm ACTION_IDS before passing game options to game_create.
 * Register once during game_create if runner_requested(). All pointers are borrowed
 * until game_destroy. No changes to the four game entry points are required. */
typedef struct {
    const char *name;
    double value;
    bool boolean; /* Serialize as false or true instead of a number. */
} runner_setting_t;

typedef struct {
    /* Advance exactly one tick from game_input and the recorded absolute look.
     * Draw the current state without swapping. The final draw is repeated for capture
     * outside the measured loop. Hash the initial and each resulting gameplay state. */
    bool (*step)(game_t *game, float elapsed_s, replay_look_t look);
    bool (*draw)(game_t *game, int32_t width, int32_t height);
    bool (*hash)(game_t *game, uint64_t *out_hash);
} runner_callbacks_t;

typedef struct {
    window_t *window;
    const perf_render_t *stats;
    const char *scene; /* Logical scene name. */
    const char *const *assets; /* Paths relative to host_base_path(). */
    size_t asset_count;
    const runner_setting_t *settings;
    size_t setting_count;
    uint32_t simulation_hz; /* Recorded automatically in settings. */
    const runner_callbacks_t *callbacks;
    /* Optional NN3D_REPLAY_INVENTORY file beside the executable. Leave assets and
     * asset_count zero to read its staged paths when playback starts. */
    const char *inventory;
    /* Opt in to per-tick CPU stage, work and fresh GPU samples in native records. */
    bool inspect;
} runner_config_t;

/* True only for a native invocation with a valid replay command line. */
bool runner_requested(void);

/* Borrow the configuration only on success. Return RUNNER_ERR_CONFIG for an invalid
 * configuration, a second registration or an invocation without a native replay. */
runner_status_t runner_configure(runner_config_t config);

#endif /* NN_RUNNER_H */
