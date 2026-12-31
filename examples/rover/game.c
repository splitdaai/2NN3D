/* game.c: the four hooks the engine's entry point calls to run the rover. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "convoy.h"
#include "lod.h"
#include "nn3d/game.h"
#include "nn3d/runner.h"
#include "rollback.h"
#include "rover.h"
#include "selftest.h"

enum {
    GAME_FIRST_ARG = 1,
    GAME_LINK_STEPS = 600,
    GAME_SWITCH = GAME_LINK_STEPS / 2,
    GAME_DECIMAL = 10,
    GAME_FRAME_DIGITS = 3,
    GAME_NS_PER_S = 1000000000,
    GAME_TARGET_HZ = 120,
    GAME_FALLBACK_HZ = 60,
    GAME_TARGET_BUDGET_NS = (GAME_NS_PER_S + GAME_TARGET_HZ / 2) / GAME_TARGET_HZ,
    GAME_FALLBACK_BUDGET_NS = (GAME_NS_PER_S + GAME_FALLBACK_HZ / 2) / GAME_FALLBACK_HZ,
    GAME_CADENCE_TOLERANCE_DIVISOR = 8,
    GAME_CADENCE_MISS_PERCENT = 75,
    GAME_OVERLOAD_PERCENT = 75,
    GAME_RECOVERY_PERCENT = 75
};

enum {
    GAME_GRAYSCALE,
    GAME_FILTERED,
    GAME_LEAN,
    GAME_QUEUE,
    GAME_MESHLETS,
    GAME_SETTINGS
};

static const char GAME_MULTIPLAYER_FLAG[] = "--multiplayer";
static const char GAME_JOIN_FLAG[] = "--join";
static const char GAME_MESHLETS_FLAG[] = "--meshlets";
static const char GAME_TRUCK_FLAG[] = "--vehicle=cybertruck";
static const char GAME_CLASSIC_FLAG[] = "--vehicle=classic";
static const char GAME_CLASSIC_SHORT[] = "--classic";
static const char GAME_TRUCK_TEST_FLAG[] = "--truck-test";
static const char GAME_REWIND_FLAG[] = "--rewind";
static const char GAME_LOGIN_FLAG[] = "--dogeos-offline";
static const char GAME_MOTION_FLAG[] = "--camera-motion";
static const char GAME_HYBRID_FLAG[] = "--hybrid-reflections";
static const char GAME_PLANAR_FLAG[] = "--planar";
static const char GAME_PLANAR_PREFIX[] = "--planar=";
static const char GAME_WARM_FLAG[] = "--warm-detail";
static const char GAME_WET_FLAG[] = "--wet-track";
static const char GAME_IBL_FLAG[] = "--ibl";
static const char GAME_GRAIN_FLAG[] = "--grain";
static const scene_grain_t GAME_TRACK_GRAIN = {.cell_m = 0.0625f, .strength = 0.6f};
static const char GAME_GRAYSCALE_FLAG[] = "--grayscale";
static const char GAME_PROBE_FLAG[] = "--probe-bounce";
static const char GAME_BAKED_FLAG[] = "--baked-bounce";
static const char GAME_LIVE_FLAG[] = "--live-bounce";
static const char GAME_REFLECTION_FLAG[] = "--local-reflections";
static const char GAME_SELF_TEST_FLAG[] = "--self-test";
static const char GAME_LOOKAHEAD_FLAG[] = "--lookahead";
static const char GAME_STREAM_FLAG[] = "--lod=stream";
static const char GAME_PREDICT_FLAG[] = "--lod=predict";
static const char GAME_FULL_FLAG[] = "--lod=full";
static const char GAME_LEAN_FLAG[] = "--lod=lean";
static const char GAME_RUN_FLAG[] = "--lod-run";
static const char GAME_HOLD_FLAG[] = "--lod-frame=";
static const char GAME_QUALITY_FLAG[] = "--quality=";
static const char GAME_QUALITY_CHECK_FLAG[] = "--quality-check";

typedef enum {
    GAME_QUALITY_HIGH = 0,
    GAME_QUALITY_LOW,
    GAME_QUALITY_AUTO120,
    GAME_QUALITY_AUTO60,
    GAME_QUALITY_INVALID
} game_quality_t;

static const struct {
    const char *name;
    quality_cfg_t cfg;
} GAME_QUALITY_MODES[GAME_QUALITY_INVALID] = {
    [GAME_QUALITY_HIGH] = {"high", {.level = QUALITY_HIGH}},
    [GAME_QUALITY_LOW] = {"low", {.level = QUALITY_LOW}},
    [GAME_QUALITY_AUTO120] = {"auto120", {
        .level = QUALITY_HIGH,
        .budget_ns = GAME_TARGET_BUDGET_NS,
        .fallback_budget_ns = GAME_FALLBACK_BUDGET_NS,
        .cadence_tolerance_ns = GAME_TARGET_BUDGET_NS / GAME_CADENCE_TOLERANCE_DIVISOR,
        .cadence_miss_percent = GAME_CADENCE_MISS_PERCENT,
        .overload_percent = GAME_OVERLOAD_PERCENT,
        .recovery_percent = GAME_RECOVERY_PERCENT
    }},
    [GAME_QUALITY_AUTO60] = {"auto60", {
        .level = QUALITY_HIGH,
        .budget_ns = GAME_FALLBACK_BUDGET_NS,
        .overload_percent = GAME_OVERLOAD_PERCENT,
        .recovery_percent = GAME_RECOVERY_PERCENT
    }}
};

/* The command line: play, or run the scripted check and exit.
 * frame_path is the optional picture the check writes, or NULL. */
typedef struct {
    game_quality_t quality;
    bool has_quality;
    bool quality_check;
    bool self_test;
    bool planar;
    bool hybrid_reflections;
    planar_preset_t planar_preset;
    bool warm_detail;
    bool wet_track;
    bool ibl;
    scene_grain_t grain;
    bool grayscale;
    rover_indirect_t indirect;
    bool multiplayer;
    bool join;
    bool offline_login;
    bool preview;
    bool lean;
    bool stream;
    bool predict;
    bool lookahead;
    bool run;
    size_t hold;
    bool rewind;
    bool motion;
    bool meshlets;
    bool truck;
    const char *frame_path;
} game_args_t;

struct game {
    rover_t rover;
    rollback_t *rollback;
    game_args_t args;
    lod_t *tour;
    runner_setting_t settings[GAME_SETTINGS];
};

/* Select play, the fixed LOD tour or the self-test. Unknown arguments are ignored. */
static game_args_t game_parse_args(int argc, char **argv);

/* Select a vehicle or its scripted drive. Return false for unrelated arguments. */
static bool game_parse_vehicle(game_args_t *args, const char *arg);

/* Process one non-null argument. Invalid sample indices fail before opening a window. */
static void game_parse_flag(game_args_t *args, const char *arg);

/* Parse preview, run mode and optional self-test output. */
static void game_parse_run(game_args_t *args, const char *arg);

/* Parse an optional named preset or choose the default for the bare flag. */
static bool game_parse_planar(planar_preset_t *out, const char *arg);

/* Read a non-null quality value, returning INVALID outside the supported modes. */
static game_quality_t game_parse_quality(const char *value);

/* Parse a decimal sample index. Return PERF_FRAME_CAPACITY if absent or out of range. */
static size_t game_parse_hold(const char *value);

/* Report invalid tour indices or mutually exclusive startup modes. */
static game_status_t game_validate_args(game_args_t args);

/* Reject incompatible quality presets or scripted quality checks. */
static game_status_t game_validate_quality(game_args_t args);

/* Apply a valid quality mode to the controller and the native window pacer. */
static game_status_t game_setup_quality(rover_t *rover, game_quality_t mode);

/* Enable requested presentation options on a fresh game. Reports failed setup. */
static game_status_t game_start(game_t *game);

/* Present one frame of a live camera tour. Translate completion or failure for the host. */
static game_status_t game_tour(lod_t *tour);

/* Runs the scripted check in place of a frame and maps its verdict to
 * GAME_DONE or GAME_ERR, so the program exits with the result. */
static game_status_t game_self_test(game_t *game, const char *frame_path);

/* Exercise both live views in place of the solo golden check. */
static game_status_t game_check_link(rover_t *rover);

/* Accept only the recorded presentation flags after the runner strips its own options. */
static bool game_replay_flags(int argc, char **argv);

/* Register the live scene of a borrowed, initialized solo game. */
static game_status_t game_configure_replay(game_t *game);

/* Advance the borrowed game once, failing on a stale player or failed tick. */
static bool game_replay_step(game_t *game, float elapsed_s, replay_look_t look);

/* Draw the borrowed game's back buffer. False on render failure. */
static bool game_replay_draw(game_t *game, int32_t width_px, int32_t height_px);

/* Write the borrowed game's world plus pending jump state. False on stale references. */
static bool game_replay_hash(game_t *game, uint64_t *out_hash);

/* Configure presentation, start the selected mode and register optional playback. */
static game_status_t game_finish_startup(game_t *game);

game_status_t game_create(game_t **out_game, int argc, char **argv)
{
    if (out_game == NULL)
        return GAME_ERR;
    *out_game = NULL;

    if (runner_requested() && !game_replay_flags(argc, argv)) {
        fprintf(stderr, "rover: replay accepts --meshlets --grayscale --lod=full|lean\n");
        return GAME_ERR;
    }
    game_args_t args = game_parse_args(argc, argv);
    game_status_t valid = game_validate_args(args);
    if (valid != GAME_OK)
        return valid;
    game_t *game = calloc(1, sizeof(*game));
    if (game == NULL)
        return GAME_ERR;
    game->args = args;
    bool interactive = !args.self_test && !args.run && !args.rewind && !runner_requested();
    rover_options_t options = {
        .meshlets = args.meshlets,
        .truck = args.truck,
        .grain = args.grain,
        .interactive = interactive,
        .planar = args.planar, .planar_preset = args.planar_preset,
        .hybrid_reflections = args.hybrid_reflections,
        .camera_motion = args.motion && interactive && !args.multiplayer
    };
    if (rover_init(&game->rover, options) != ROVER_OK) {
        free(game);
        return GAME_ERR;
    }
    game_status_t status = game_finish_startup(game);
    if (status != GAME_OK) {
        game_destroy(game);
        return status;
    }
    *out_game = game;
    return GAME_OK;
}

input_t *game_input(game_t *game)
{
    if (game == NULL)
        return NULL;
    return &game->rover.input;
}

game_status_t game_frame(game_t *game)
{
    if (game == NULL)
        return GAME_ERR;
    if (game->rollback) {
        const input_t *input = &game->rover.input;
        if (input_has_quit(input) || input_is_pressed(input, DEMO_ACTION_QUIT))
            return GAME_DONE;
        if (rollback_frame(game->rollback, game->args.self_test) != ROVER_OK)
            return GAME_ERR;
        if (game->args.self_test) {
            if (selftest_picture(&game->rover, game->args.frame_path) != SELFTEST_OK)
                return GAME_ERR;
            return GAME_DONE;
        }
        window_swap(game->rover.window);
        return GAME_OK;
    }
    if (game->args.self_test && game->args.multiplayer)
        return game_check_link(&game->rover);
    if (game->args.self_test)
        return game_self_test(game, game->args.frame_path);
    if (game->tour)
        return game_tour(game->tour);
    bool quit = false;
    rover_status_t status = rover_frame(&game->rover, &quit);
    if (status != ROVER_OK)
        return GAME_ERR;
    if (quit)
        return GAME_DONE;
    return GAME_OK;
}

void game_destroy(game_t *game)
{
    if (game == NULL)
        return;
    lod_destroy(game->tour);
    rollback_destroy(game->rollback);
    rover_deinit(&game->rover);
    free(game);
}

static game_args_t game_parse_args(int argc, char **argv)
{
    game_args_t args = {.hold = NN_NONE};
#ifdef NN3D_ROVER_THIN
    args.lean = true;
#elif defined(NN3D_ROVER_STREAM)
    args.stream = true;
#endif
    if (argv == NULL)
        return args;
    for (int idx = GAME_FIRST_ARG; idx < argc; idx++) {
        if (argv[idx])
            game_parse_flag(&args, argv[idx]);
    }
    assert(args.frame_path == NULL || args.self_test);
    return args;
}

static void game_parse_flag(game_args_t *args, const char *arg)
{
    assert(args && arg);
    const size_t quality_prefix = sizeof(GAME_QUALITY_FLAG) - 1;
    if (game_parse_vehicle(args, arg))
        return;
    if (strncmp(arg, GAME_QUALITY_FLAG, quality_prefix) == 0) {
        args->quality = args->has_quality ? GAME_QUALITY_INVALID :
                        game_parse_quality(arg + quality_prefix);
        args->has_quality = true;
        return;
    }
    if (strcmp(arg, GAME_QUALITY_CHECK_FLAG) == 0) {
        args->quality_check = true;
    } else if (strcmp(arg, GAME_SELF_TEST_FLAG) == 0) {
        args->self_test = true;
    } else if (strcmp(arg, GAME_MULTIPLAYER_FLAG) == 0) {
        args->multiplayer = true;
    } else if (strcmp(arg, GAME_JOIN_FLAG) == 0) {
        args->join = true;
    } else if (strcmp(arg, GAME_LOGIN_FLAG) == 0) {
        args->offline_login = true;
    } else if (strcmp(arg, GAME_REWIND_FLAG) == 0) {
        args->rewind = true;
    } else if (strcmp(arg, GAME_MOTION_FLAG) == 0) {
        args->motion = true;
    } else if (strcmp(arg, GAME_GRAYSCALE_FLAG) == 0) {
        args->grayscale = true;
    } else if (strcmp(arg, GAME_WET_FLAG) == 0) {
        args->wet_track = true;
    } else if (strcmp(arg, GAME_BAKED_FLAG) == 0) {
        args->indirect.baked = true;
    } else if (strcmp(arg, GAME_LIVE_FLAG) == 0) {
        args->indirect.live = true;
    } else if (strcmp(arg, GAME_REFLECTION_FLAG) == 0) {
        args->indirect.reflection = true;
    } else {
        game_parse_run(args, arg);
    }
}

static void game_parse_run(game_args_t *args, const char *arg)
{
    assert(args && arg);
    size_t prefix = sizeof(GAME_HOLD_FLAG) - 1;
    if (strcmp(arg, GAME_PROBE_FLAG) == 0) {
        args->indirect.probes = true;
    } else if (strcmp(arg, GAME_GRAIN_FLAG) == 0) {
        args->grain = GAME_TRACK_GRAIN;
    } else if (strcmp(arg, GAME_HYBRID_FLAG) == 0) {
        args->planar = true;
        args->hybrid_reflections = true;
    } else if (game_parse_planar(&args->planar_preset, arg)) {
        args->planar = true;
    } else if (strcmp(arg, GAME_IBL_FLAG) == 0) {
        args->ibl = true;
    } else if (strcmp(arg, GAME_WARM_FLAG) == 0) {
        args->warm_detail = true;
    } else if (strcmp(arg, GAME_LEAN_FLAG) == 0 || strcmp(arg, GAME_FULL_FLAG) == 0 ||
               strcmp(arg, GAME_STREAM_FLAG) == 0 || strcmp(arg, GAME_PREDICT_FLAG) == 0) {
        args->predict = strcmp(arg, GAME_PREDICT_FLAG) == 0;
#ifndef __EMSCRIPTEN__
        args->stream = args->predict || strcmp(arg, GAME_STREAM_FLAG) == 0;
#endif
        args->preview = true;
        args->lean = strcmp(arg, GAME_LEAN_FLAG) == 0;
    } else if (strcmp(arg, GAME_MESHLETS_FLAG) == 0) {
        args->meshlets = true;
    } else if (strcmp(arg, GAME_LOOKAHEAD_FLAG) == 0) {
        args->lookahead = true;
    } else if (strcmp(arg, GAME_RUN_FLAG) == 0) {
        args->run = true;
    } else if (strncmp(arg, GAME_HOLD_FLAG, prefix) == 0) {
        args->run = true;
        args->hold = game_parse_hold(arg + prefix);
    } else if (args->self_test && !args->frame_path && arg[0] != '-') {
        args->frame_path = arg;
    }
}

static bool game_parse_planar(planar_preset_t *out, const char *arg)
{
    assert(out && arg);
    if (!strcmp(arg, GAME_PLANAR_FLAG)) {
        *out = PLANAR_QUALITY;
        return true;
    }
    const size_t prefix = sizeof(GAME_PLANAR_PREFIX) - 1;
    return !strncmp(arg, GAME_PLANAR_PREFIX, prefix) && planar_preset_parse(out, arg + prefix);
}

static game_quality_t game_parse_quality(const char *value)
{
    assert(value);
    for (size_t mode = 0; mode < GAME_QUALITY_INVALID; ++mode) {
        if (strcmp(value, GAME_QUALITY_MODES[mode].name) == 0)
            return (game_quality_t)mode;
    }
    return GAME_QUALITY_INVALID;
}

static bool game_parse_vehicle(game_args_t *args, const char *arg)
{
    assert(args && arg);
    if (strcmp(arg, GAME_TRUCK_TEST_FLAG) == 0) {
        args->truck = true;
        args->self_test = true;
    } else if (strcmp(arg, GAME_TRUCK_FLAG) == 0) {
        args->truck = true;
    } else if (strcmp(arg, GAME_CLASSIC_FLAG) == 0 || strcmp(arg, GAME_CLASSIC_SHORT) == 0) {
        args->truck = false;
    } else {
        return false;
    }
    return true;
}

static size_t game_parse_hold(const char *value)
{
    assert(value);
    if (!value[0])
        return PERF_FRAME_CAPACITY;
    size_t frame = 0;
    for (size_t i = 0; i < GAME_FRAME_DIGITS && value[i]; ++i) {
        if (value[i] < '0' || value[i] > '9')
            return PERF_FRAME_CAPACITY;
        frame = frame * GAME_DECIMAL + (size_t)(value[i] - '0');
        if (!value[i + 1] && frame < PERF_FRAME_CAPACITY)
            return frame;
    }
    return PERF_FRAME_CAPACITY;
}

static game_status_t game_validate_args(game_args_t args)
{
    if (args.join && (args.offline_login || args.multiplayer || args.run ||
                      args.self_test || args.rewind || runner_requested())) {
        fprintf(stderr, "rover: --join requires interactive online sign-in\n");
        return GAME_ERR;
    }
#ifndef NN3D_ROVER_MATCH
    if (args.join) {
        fprintf(stderr, "rover: --join requires DogeOS sign-in and WSS\n");
        return GAME_ERR;
    }
#endif
    if (args.truck && (args.multiplayer || args.rewind)) {
        fprintf(stderr, "rover: multiplayer and rewind require --vehicle=classic\n");
        return GAME_ERR;
    }
    game_status_t quality = game_validate_quality(args);
    if (quality != GAME_OK)
        return quality;
    if (args.hold != NN_NONE && args.hold >= PERF_FRAME_CAPACITY) {
        fprintf(stderr, "rover: invalid LOD frame index\n");
        return GAME_ERR;
    }
    if (args.run && (args.multiplayer || args.self_test || args.rewind)) {
        fprintf(stderr, "rover: run the LOD tour separately from other modes\n");
        return GAME_ERR;
    }
    if (args.offline_login && (args.run || args.self_test || args.rewind || args.multiplayer)) {
        fprintf(stderr, "rover: --dogeos-offline requires interactive solo play\n");
        return GAME_ERR;
    }
    if (args.rewind && args.multiplayer) {
        fprintf(stderr, "rover: choose either --rewind or --multiplayer\n");
        return GAME_ERR;
    }
    return GAME_OK;
}

static game_status_t game_finish_startup(game_t *game)
{
    assert(game);
    if (game->args.ibl && skybox_prepare_lighting(&game->rover.demo.sky) != SKYBOX_OK) {
        fprintf(stderr, "rover: cannot prepare sky lighting\n");
        return GAME_ERR;
    }
    game_status_t status = game_setup_quality(&game->rover, game->args.quality);
    if (status == GAME_OK)
        status = game_start(game);
    if (status == GAME_OK && runner_requested())
        status = game_configure_replay(game);
    if (status == GAME_OK && game->args.warm_detail && !game->args.preview &&
        !game->args.stream && !game->args.run && !runner_requested()) {
        rover_t *rover = &game->rover;
        demo_status_t staged = demo_stage_detail(&rover->demo, !rover->lean_lod);
        if (staged == DEMO_OK)
            rover->warm_limit_ns = GAME_TARGET_BUDGET_NS;
        else {
            fprintf(stderr, "rover: optional detail staging failed (%d)\n", (int)staged);
            if (game->args.self_test)
                return GAME_ERR;
        }
    }
    return status;
}

static game_status_t game_validate_quality(game_args_t args)
{
    if (args.quality == GAME_QUALITY_INVALID) {
        fprintf(stderr, "rover: choose one quality preset: auto120, auto60, low or high\n");
        return GAME_ERR;
    }
    if (args.quality != GAME_QUALITY_HIGH && (args.run || args.rewind)) {
        fprintf(stderr, "rover: the LOD and rewind runs use high quality\n");
        return GAME_ERR;
    }
    bool adaptive_check = args.self_test && args.quality == GAME_QUALITY_AUTO60 &&
                          !args.multiplayer && !args.frame_path && !args.grayscale;
    if (args.quality_check && !adaptive_check) {
        fprintf(stderr, "rover: --quality-check requires a solo --self-test --quality=auto60\n");
        return GAME_ERR;
    }
    if (args.self_test && !args.quality_check && args.quality != GAME_QUALITY_HIGH &&
        (args.quality != GAME_QUALITY_LOW || args.multiplayer)) {
        fprintf(stderr, "rover: --self-test supports high quality and solo low quality\n");
        return GAME_ERR;
    }
    return GAME_OK;
}

static game_status_t game_setup_quality(rover_t *rover, game_quality_t mode)
{
    assert(rover && mode < GAME_QUALITY_INVALID);
    if (quality_init(&rover->quality, GAME_QUALITY_MODES[mode].cfg) != QUALITY_OK)
        return GAME_ERR;
    window_set_frame_budget(rover->window, rover->quality.budget_ns);
    return GAME_OK;
}

static game_status_t game_start(game_t *game)
{
    assert(game);
    rover_status_t status = ROVER_OK;
    if (game->args.multiplayer)
        status = rover_enable_multiplayer(&game->rover);
    else if (game->args.rewind)
        status = rollback_create(&game->rollback, &game->rover);
    else if (game->args.offline_login)
        status = rover_login_init(&game->rover.login);
#if defined(NN3D_ROVER_DOGEOS_WEB) || defined(NN3D_ROVER_DOGEOS_DESKTOP)
    else if (!game->args.run && !game->args.self_test && !runner_requested())
        status = rover_login_bind(&game->rover.login, game->args.join);
#endif
    if (status == ROVER_OK && game->args.grayscale)
        status = rover_enable_grayscale(&game->rover);
    if (status != ROVER_OK)
        return GAME_ERR;
    rover_indirect_t indirect = game->args.indirect;
    if ((indirect.baked || indirect.live || indirect.probes || indirect.reflection) &&
        rover_enable_indirect(&game->rover, indirect) != ROVER_OK)
        return GAME_ERR;
    if (game->args.wet_track) {
        game->rover.demo.wet_track = true;
        game->rover.demo.lights = true;
        game->rover.demo.show_grass = true;
    }
    game->rover.lean_lod = game->args.lean;
    game->rover.stream_lod = game->args.stream;
    game->rover.predict_lod = game->args.predict;
    game->rover.lookahead = game->args.lookahead;
    game->rover.demo.show_queue = game->args.preview;
    if (!game->args.run)
        return GAME_OK;
    lod_status_t started = lod_create(&game->tour, &game->rover, game->args.hold);
    if (started == LOD_OK)
        return GAME_OK;
    fprintf(stderr, "rover: LOD tour unavailable (status %d)\n", (int)started);
    return GAME_ERR;
}

static game_status_t game_tour(lod_t *tour)
{
    assert(tour);
    lod_status_t status = lod_frame(tour);
    if (status == LOD_OK)
        return GAME_OK;
    if (status == LOD_DONE)
        return GAME_DONE;
    fprintf(stderr, "rover: LOD tour stopped (status %d)\n", (int)status);
    return GAME_ERR;
}

static game_status_t game_self_test(game_t *game, const char *frame_path)
{
    assert(game && game->args.self_test);
    assert(!game->rollback && !game->rover.convoy);
    selftest_status_t verdict = game->args.quality_check ?
                               selftest_adaptive_quality(&game->rover) :
                               selftest_run(&game->rover, frame_path);

    if (verdict != SELFTEST_OK) {
        fprintf(stderr, "rover: self-test failed (status %d)\n", (int)verdict);
        return GAME_ERR;
    }
    printf("self-test ok\n");
    return GAME_DONE;
}

static game_status_t game_check_link(rover_t *rover)
{
    assert(rover && rover->convoy);
    for (size_t i = 0; i < GAME_LINK_STEPS; i++) {
        if (i == GAME_SWITCH) {
            input_feed_key(&rover->input, INPUT_KEY_TAB, true);
            convoy_latch(rover->convoy, &rover->input);
            input_feed_key(&rover->input, INPUT_KEY_TAB, false);
        }
        rover_status_t status = rover_tick(rover);
        if (status != ROVER_OK)
            return GAME_ERR;
    }
    if (!convoy_is_live(rover->convoy))
        return GAME_ERR;
    rover_status_t status = rover_draw(rover, false);
    return status == ROVER_OK ? GAME_DONE : GAME_ERR;
}

static bool game_replay_flags(int argc, char **argv)
{
    assert(argv);
    for (int idx = GAME_FIRST_ARG; idx < argc; ++idx) {
        const char *arg = argv[idx];
        if (!arg || (strcmp(arg, GAME_GRAYSCALE_FLAG) != 0 &&
                     strcmp(arg, GAME_MESHLETS_FLAG) != 0 &&
                     strcmp(arg, GAME_LEAN_FLAG) != 0 && strcmp(arg, GAME_FULL_FLAG) != 0))
            return false;
    }
    return true;
}

static game_status_t game_configure_replay(game_t *game)
{
    assert(game && game->rover.window);
    assert(!game->tour && !game->rollback);
    static const runner_callbacks_t callbacks = {
        .step = game_replay_step, .draw = game_replay_draw, .hash = game_replay_hash
    };
    const rover_t *rover = &game->rover;
    game->settings[GAME_GRAYSCALE] = (runner_setting_t){
        .name = "grayscale", .value = render_post_is_live(&rover->grayscale), .boolean = true
    };
    game->settings[GAME_FILTERED] = (runner_setting_t){
        .name = "filtered_shadows", .value = rover->demo.filtered_shadows, .boolean = true
    };
    game->settings[GAME_LEAN] = (runner_setting_t){
        .name = "lean_lod", .value = rover->lean_lod, .boolean = true
    };
    game->settings[GAME_QUEUE] = (runner_setting_t){
        .name = "show_queue", .value = rover->demo.show_queue, .boolean = true
    };
    game->settings[GAME_MESHLETS] = (runner_setting_t){
        .name = "meshlets", .value = game->args.meshlets, .boolean = true
    };
    runner_status_t status = runner_configure((runner_config_t){
        .window = rover->window, .stats = &rover->renderer.stats, .callbacks = &callbacks,
        .scene = "assets/course.txt", .inventory = "rover-replay-assets.txt",
        .settings = game->settings, .setting_count = GAME_SETTINGS, .simulation_hz = ROVER_SIM_HZ
    });
    if (status != RUNNER_OK) {
        fputs("rover: RUNNER_ERR_CONFIG: invalid replay configuration\n", stderr);
        return GAME_ERR;
    }
    return GAME_OK;
}

static bool game_replay_step(game_t *game, float elapsed_s, replay_look_t look)
{
    assert(game);
    rover_t *rover = &game->rover;
    assert(rover->control.cfg.scene == &rover->scene);
    if (elapsed_s != rover->timestep.cfg.step_s)
        return false;
    if (replay_apply_look(&rover->control, look) != REPLAY_OK)
        return false;
    return rover_tick(rover) == ROVER_OK;
}

static bool game_replay_draw(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game);
    assert(width_px > 0 && height_px > 0);
    /* rover_draw queries the drawable dimensions itself. */
    (void)width_px;
    (void)height_px;
    return rover_draw(&game->rover, demo_shows_colliders(&game->rover.demo)) == ROVER_OK;
}

static bool game_replay_hash(game_t *game, uint64_t *out_hash)
{
    assert(game);
    assert(out_hash);
    const control_t *control = &game->rover.control;
    replay_status_t status = replay_hash(&game->rover.physics, out_hash);
    if (status != REPLAY_OK)
        return false;
    *out_hash = replay_hash_control(*out_hash, control);
    return true;
}
