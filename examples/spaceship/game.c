/* game.c owns the playable flight, camera and scene presentation. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/audio.h"
#include "nn3d/game.h"
#include "nn3d/host.h"
#include "nn3d/particle_gpu.h"
#include "nn3d/path.h"
#include "nn3d/quality.h"
#include "nn3d/render.h"
#include "nn3d/reload.h"
#include "nn3d/runner.h"
#include "nn3d/window.h"

#include "signal_colors.h"
#include "view.h"
#ifdef SPACESHIP_WEB_CHART
#include "chart.h"
#endif
#ifndef __EMSCRIPTEN__
#include "wings.h"
#endif
#ifdef SPACESHIP_TESTS
#include "scenario.h"
#endif

enum {
    FLIGHT_WIDTH_PX = 960,
    FLIGHT_HEIGHT_PX = 540,
    FLIGHT_TITLE_BYTES = 80,
    FLIGHT_TEST_FRAMES = 24,
    FLIGHT_TEST_HZ = 60,
    FLIGHT_MAX_ARGS = 3,
    FLIGHT_JETS = 2,
    FLIGHT_LAMPS_PER_GATE = 8,
    FLIGHT_LAMPS = SPACESHIP_GATE_COUNT * FLIGHT_LAMPS_PER_GATE,
    FLIGHT_MIN_HULL_PIXELS = 256,
    FLIGHT_MIN_HUD_PIXELS = 32,
    FLIGHT_HUD_END_X = 160,
    FLIGHT_HUD_END_Y = 32,
    FLIGHT_HUD_WHITE = 220,
    FLIGHT_CENTER_DIV = 4,
    FLIGHT_HALF_DIV = 2,
    FLIGHT_RGBA = 4,
    FLIGHT_RED = 0,
    FLIGHT_GREEN = 1,
    FLIGHT_BLUE = 2,
    FLIGHT_HULL_BLUE_MIN = 100,
    FLIGHT_HULL_COLOR_DELTA = 30
};

typedef enum {
    SHIP_OK = 0,
    SHIP_ERR_OPTION,
    SHIP_ERR_ALLOC,
    SHIP_ERR_QUALITY,
    SHIP_ERR_REPLAY,
    SHIP_ERR_ASSET,
    SHIP_ERR_SHADER,
    SHIP_ERR_POST,
    SHIP_ERR_PREVIEW,
    SHIP_ERR_WINGS,
    SHIP_ERR_HULL,
    SHIP_ERR_RENDERER,
    SHIP_ERR_PREPARE,
    SHIP_ERR_EXHAUST,
    SHIP_ERR_TEMPORAL,
    SHIP_ERR_COURSE,
    SHIP_ERR_LAMPS,
    SHIP_ERR_INPUT,
    SHIP_ERR_CONTROLLER,
    SHIP_ERR_CLOCK,
    SHIP_ERR_VIEW,
    SHIP_ERR_SCENE,
    SHIP_ERR_BEACONS,
    SHIP_ERR_INSTANCES,
    SHIP_ERR_STREAM,
    SHIP_ERR_FACE,
    SHIP_ERR_SCENARIO,
    SHIP_ERR_WIND,
    SHIP_ERR_COMMAND,
    SHIP_ERR_STEP,
    SHIP_ERR_SHADOW,
    SHIP_ERR_SKY,
    SHIP_ERR_DRAW,
    SHIP_ERR_COMMANDS,
    SHIP_ERR_INSPECTION,
    SHIP_ERR_INSTRUMENTS,
    SHIP_ERR_HUD,
    SHIP_ERR_CAPTURE,
    SHIP_ERR_GRAYSCALE,
    SHIP_ERR_PIXELS,
    SHIP_ERR_MATERIAL,
    SHIP_ERR_SELF_TEST,
    SHIP_ERR_DEPTH_ALLOC,
    SHIP_ERR_DEPTH_CAPTURE,
    SHIP_ERR_DEPTH_BIND,
    SHIP_ERR_SIGNAL_ALLOC,
    SHIP_ERR_SIGNAL_BIND,
    SHIP_ERR_SIGNAL_CHECK,
    SHIP_ERR_LIGHTS
} ship_status_t;

/* Propagate errors in helpers which do not acquire resources. */
#define SHIP_TRY(expr)                          \
    do {                                        \
        ship_status_t ship_result_ = (expr);    \
        if (ship_result_ != SHIP_OK)            \
            return ship_result_;                \
    } while (0)

static const char *const SHIP_ERRORS[] = {
    [SHIP_ERR_OPTION] = "unknown or conflicting options",
    [SHIP_ERR_ALLOC] = "memory allocation failed",
    [SHIP_ERR_QUALITY] = "resolution controller setup failed",
    [SHIP_ERR_REPLAY] = "replay registration failed",
    [SHIP_ERR_ASSET] = "asset path is invalid or too long",
    [SHIP_ERR_SHADER] = "grayscale shader could not be read",
    [SHIP_ERR_POST] = "post-processing setup failed",
    [SHIP_ERR_PREVIEW] = "preview reload failed",
    [SHIP_ERR_WINGS] = "folding wing setup failed",
    [SHIP_ERR_HULL] = "hull presentation failed",
    [SHIP_ERR_RENDERER] = "renderer initialization failed",
    [SHIP_ERR_PREPARE] = "render feature preparation failed",
    [SHIP_ERR_EXHAUST] = "exhaust particle setup failed",
    [SHIP_ERR_TEMPORAL] = "temporal resolve state is inconsistent",
    [SHIP_ERR_COURSE] = "course asset setup failed",
    [SHIP_ERR_LAMPS] = "gate lamp placement failed",
    [SHIP_ERR_INPUT] = "input map setup failed",
    [SHIP_ERR_CONTROLLER] = "flight controller setup failed",
    [SHIP_ERR_CLOCK] = "fixed clock failed",
    [SHIP_ERR_VIEW] = "chase view failed",
    [SHIP_ERR_SCENE] = "course placement failed",
    [SHIP_ERR_BEACONS] = "beacon placement failed",
    [SHIP_ERR_INSTANCES] = "beacons did not draw any instances",
    [SHIP_ERR_STREAM] = "beacons streamed static transforms",
    [SHIP_ERR_FACE] = "occluder binding failed",
    [SHIP_ERR_SCENARIO] = "scripted flight failed",
    [SHIP_ERR_WIND] = "tail simulation failed",
    [SHIP_ERR_COMMAND] = "flight input rejected",
    [SHIP_ERR_STEP] = "fixed flight step failed",
    [SHIP_ERR_SHADOW] = "shadow center is unavailable",
    [SHIP_ERR_SKY] = "atmosphere sampling failed",
    [SHIP_ERR_DRAW] = "frame submission failed",
    [SHIP_ERR_COMMANDS] = "command replay failed",
    [SHIP_ERR_INSPECTION] = "inspector draw failed",
    [SHIP_ERR_INSTRUMENTS] = "instrument text does not fit",
    [SHIP_ERR_HUD] = "instrument draw failed",
    [SHIP_ERR_CAPTURE] = "framebuffer read failed",
    [SHIP_ERR_GRAYSCALE] = "grayscale pass left colored pixels",
    [SHIP_ERR_PIXELS] = "framebuffer content check failed",
    [SHIP_ERR_MATERIAL] = "scalar GGX program was not selected",
    [SHIP_ERR_SELF_TEST] = "flight self-test failed",
    [SHIP_ERR_DEPTH_ALLOC] = "depth pyramid allocation failed",
    [SHIP_ERR_DEPTH_CAPTURE] = "hull depth capture failed",
    [SHIP_ERR_DEPTH_BIND] = "depth source binding failed",
    [SHIP_ERR_SIGNAL_ALLOC] = "gate signal allocation failed",
    [SHIP_ERR_SIGNAL_BIND] = "gate signal binding failed",
    [SHIP_ERR_SIGNAL_CHECK] = "gate signal self-test failed",
    [SHIP_ERR_LIGHTS] = "gate lighting did not filter candidates"
};

/* Adapt only the scene resolution. Retain the full display for output and HUD. */
static const quality_cfg_t FLIGHT_BUDGET = {
    .level = QUALITY_HIGH, .budget_ns = 6944444,
    .overload_percent = 75, .recovery_percent = 70,
    .scene_percent = {[QUALITY_LOW] = 75, [QUALITY_BALANCED] = 88, [QUALITY_HIGH] = 100}
};
static const float FLIGHT_CUT_S = 0.25f;
static const double FLIGHT_NS_TO_S = 1e-9;
static const float FLIGHT_TEST_MIN_SPEED_MPS = 10;
static const float FLIGHT_TEST_MIN_TRAVEL_M = 2;
static const vec3_t FLIGHT_NOZZLES[FLIGHT_JETS] = {
    {-1.25f, 0, 1.3f}, {1.25f, 0, 1.3f}
};
static const particle_jet_t FLIGHT_JET = {
    .velocity_mps = {0, 0, 7}, .spread_mps = {0.8f, 0.8f, 1.5f},
    .radiance = {0.008f, 0.09f, 0.32f}, .radius_m = 0.12f, .lifetime_s = 0.28f, .count = 96
};
static const char FLIGHT_COMPARE[] =
    "in vec2 v_uv;\n"
    "uniform sampler2D u_scene;\n"
    "uniform sampler2D u_stage;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "    color = mix(texture(u_scene, v_uv), texture(u_stage, v_uv), step(0.5, v_uv.x));\n"
    "}\n";
static const char FLIGHT_EXTRA_USAGE[] =
#ifndef NN3D_NO_INSTANCES
    "       spaceship --signal-colors [--self-test]\n"
#endif
    "       spaceship --clustered [--self-test]\n"
    "       spaceship --depth-pyramid [--self-test]\n"
    "       spaceship --atmosphere [--self-test]\n";
static const float FLIGHT_ATMOSPHERE_TOP_M = 80000;
static const float FLIGHT_AEROSOL_DEPTH = 0.055f;
static const float FLIGHT_SOLAR_INTENSITY = 3;
static const vec3_t FLIGHT_SUN = {0.32f, 0.34f, -1};
static const render_env_t FLIGHT_LIGHT = {
    .clear_color = {0.009f, 0.016f, 0.034f},
    .light_dir = {0.3f, -0.9f, -0.3f},
    .sun_color = {0.78f, 0.89f, 1},
    .sun_intensity = 1.6f,
    .ambient = 0.45f,
    /* Course mesh buffers and texture contents stay immutable throughout a flight. */
    .shadow = {.radius_m = 40, .bias = 0.001f, .strength = 0.6f,
               .filtered = true, .cache_revision = 1},
    .sky_intensity = 1,
    .exposure = 1,
    .sky_ambient = {0.12f, 0.19f, 0.29f}
};

/* Pixel counts from separate screen regions, with the framebuffer origin at bottom left. */
typedef struct {
    bool monochrome;
    bool atmosphere;
    size_t hull;
    size_t peer;
    size_t sky;
    size_t hud;
} flight_pixels_t;

struct game {
    renderer_t renderer;
#ifdef SPACESHIP_WEB_CHART
    web_inset_t chart;
    bool show_chart;
    bool gpu_chart;
#endif
    spaceship_view_t view;
    window_t *window;
    input_t input;
    inspector_t inspector;
    bool inspecting;
    spaceship_pilot_t pilot;
    flight_t controller;
    timestep_t clock;
    spaceship_course_t course;
    audio_sound_t *camera_cue;
    draw_commands_t *commands;
    light_t *lamps;
    spaceship_signals_t *signals;
    nn_ref_t lamp_origin;
    bool clustered;
    render_post_t grayscale;
    render_post_t comparison;
    particle_gpu_t *exhaust;
    double exhaust_s;
    bool jets;
#ifndef __EMSCRIPTEN__
    spaceship_wings_t wings;
    bool preview;
    float preview_s;
    reload_t edits;
#endif
    quality_t resolution;
    bool temporal;
    bool motion_vectors;
    bool supersample;
    bool reset_history;
    draw_occluder_t face;
    bool occlusion;
    bool filtered;
    bool beacons;
    bool monochrome;
    bool split;
    bool atmosphere;
    bool expect_peer;
    bool specialize_materials;
    size_t test_frames;
#ifdef SPACESHIP_TESTS
    scenario_t scenario;
#endif
    uint64_t last_ns;
    size_t frames;
    size_t title_gate;
    int32_t title_speed;
    bool title_ready;
    bool self_test;
    bool renderer_ready;
    bool calibrate;
#ifdef NN3D_DRAW_TRACE
    bool profile_draws;
#endif
};

typedef struct {
    game_t *game;
    const render_pass_t *pass;
    hud_view_t hud;
} flight_picture_t;

/* Translate internal failures at the engine boundary. Print the failed operation once. */
static game_status_t flight_report(ship_status_t status);

/* Print the allowed command line for an invalid mode. */
static void flight_usage(void);

#ifdef SPACESHIP_TESTS
/* Configure the borrowed test game for a required scenario name. Reject unknown names. */
static ship_status_t flight_scenario(game_t *game, const char *option);

/* Snap a borrowed game to its final test pose. Report wind or view failures. */
static ship_status_t flight_scenario_pose(game_t *game);
#endif

/* Configure one mode on a fresh borrowed game from the host arguments.
 * Report option, allocation or quality setup failures. */
static ship_status_t flight_options(game_t *game, int argc, char **argv);

#ifdef NN3D_DRAW_TRACE
/* Print the observed peaks in submission cost, streamed bytes and sampled GPU duration. */
static void flight_profile(render_trace_t *trace);
#endif

/* Set up a borrowed game's selected effect. Report allocation or option failures. */
static ship_status_t flight_effect_option(game_t *game, const char *option);

/* Select one display mode on a fresh game. False for an unknown option. */
static bool flight_display_mode(game_t *game, const char *option);

#ifndef __EMSCRIPTEN__
/* Register the fixed-step pilot and the same scene and HUD as interactive flight. */
static ship_status_t flight_register(game_t *game);

/* The runner requires a bool step callback. Reject absolute angles or failed controls. */
static bool flight_replay_step(game_t *game, float elapsed_s, replay_look_t look);

/* The runner requires a bool draw callback. Report the frame error before returning false. */
static bool flight_replay_draw(game_t *game, int32_t width_px, int32_t height_px);

/* Hash a stable sequence of pilot fields without any struct padding. */
static bool flight_replay_hash(game_t *game, uint64_t *out);
#endif

/* Submit the optional grayscale effect before loading the course. */
static ship_status_t flight_grayscale(render_post_t *post);

#ifndef __EMSCRIPTEN__
/* Reload the required game's preview. Failed edits retain the old set during play.
 * A scripted run treats invalid paths or a rejected edit as a failure. */
static ship_status_t flight_reload(game_t *game);

/* Apply an optional hull replacement for this draw. Fail on a pose or scene error. */
static ship_status_t flight_hull(game_t *game, render_pass_t *pass);
#endif

/* The window context callback returns bool. Report failures restoring a borrowed game. */
static bool flight_context(void *user, bool restored);

/* Prepare optional materials for the required game. Report upload, reload or shader errors. */
static ship_status_t flight_effects(game_t *game);

/* Build the renderer and course with optional saved windsock motion. */
static ship_status_t flight_graphics(game_t *game, const windsock_t *saved);

/* Position two rows of cool approach lamps at each gate for the optional lights view. */
static ship_status_t flight_lamps(game_t *game);

/* Set up the scene, the chase eye and the input map. */
static ship_status_t flight_setup(game_t *game);

/* Snap the required game's view to its pilot. Report a failed pose or snapshot. */
static ship_status_t flight_snap(game_t *game);

/* Rebuild a required flight graph. The saved wind may be NULL. Report placement failures. */
static ship_status_t flight_scene(game_t *game, const windsock_t *saved);

/* Read the input map and step the shared pilot, or drive fixed smoke input. */
static ship_status_t ship_frame(game_t *game, float elapsed);

/* Handle the required game's optional camera cue. Disable audio after a playback error. */
static void flight_play_cue(game_t *game);

/* Apply borrowed controls to a running game. Report reload, reset or step failures. */
static ship_status_t flight_controls(game_t *game, const input_t *input, float elapsed);

/* Run the fixed steps from one frame's latched controls. */
static ship_status_t flight_advance(game_t *game, const input_t *input, float elapsed);

/* Expose current speed and course progress in the native and browser title. */
static void flight_update_title(game_t *game);

/* Place the borrowed game's optional jets. Report a missing hull or rejected emitter. */
static ship_status_t flight_exhaust(game_t *game);

/* Follow the interpolated race clock for beacons. Other modes use zero. */
static float flight_row_time(const game_t *game, float alpha);

/* Render the interpolated ship and its chase view. */
static ship_status_t flight_draw(game_t *game, int32_t width_px, int32_t height_px);

/* Present a prepared view after optional startup calibration. Propagate draw or HUD errors. */
static ship_status_t flight_compose(game_t *game, const render_pass_t *pass);

/* Prepare the view from the borrowed game. Require all pointers. The pass may borrow day
 * through the draw. Report lighting, signal or hull failures. */
static ship_status_t flight_prepare_pass(game_t *game, render_pass_t *pass, daylight_t *day);

/* Apply the borrowed game's lighting to the pass, which may borrow day for this draw.
 * All inputs are required. Fail on an invalid scene node or sky sample. */
static ship_status_t flight_lighting(const game_t *game, render_pass_t *pass, daylight_t *day);

/* Present a drawable frame for the borrowed game. Report render or self-test failure. */
static game_status_t flight_present(game_t *game, int32_t width_px, int32_t height_px);

/* Handle one inspection command against the completed flight pass. */
static ship_status_t flight_inspect(game_t *game, const render_pass_t *pass);

/* Submit the course. In command test mode, replay the opening view before advancing. */
static ship_status_t flight_render(game_t *game, const render_pass_t *pass);

/* Replay one frozen view and its instruments without advancing the pilot. */
static bool flight_trial(void *context);

/* Run the opt-in device trial once. Exclude loading time from the flight clock. */
static void flight_calibrate(flight_picture_t *picture);

/* Overlay the flight instruments after the optional grayscale pass. */
static ship_status_t flight_hud(game_t *game, hud_view_t view);

/* Check a required game's framebuffer. Report allocation, readback or image failures. */
static ship_status_t flight_capture(const game_t *game, hud_view_t view);

/* Verify the visible ship, HUD and camera after the scripted frames. */
static ship_status_t flight_check(game_t *game, int32_t width_px, int32_t height_px);

/* Verify the selected gate effect on the borrowed game's final scripted frame. */
static ship_status_t flight_check_gates(const game_t *game);

/* Reject a missing instance draw or streamed transforms on a beacon flight. */
static ship_status_t flight_check_beacons(const perf_render_t *stats);

/* Inspect the framebuffer in the ship and HUD regions and reject any colour in gray mode. */
static ship_status_t flight_picture(const game_t *game, const uint8_t *pixels, hud_view_t view);

/* Count visible instruments, ships and sky in one bottom-up row. */
static void flight_measure_row(flight_pixels_t *counts, const uint8_t *row, hud_view_t view,
                               int32_t y);

/* Reject residual colour anywhere in a monochrome frame, including the gate rails. */
static bool flight_is_gray(const uint8_t *pixels, size_t count);

game_status_t game_create(game_t **out_game, int argc, char **argv)
{
    assert(out_game);
    *out_game = NULL;
    game_t *game = calloc(1, sizeof(*game));
    if (!game)
        return flight_report(SHIP_ERR_ALLOC);
    *out_game = game;
    ship_status_t options = flight_options(game, argc, argv);
    if (options == SHIP_ERR_OPTION) {
        flight_usage();
        return GAME_ERR;
    }
    if (options != SHIP_OK)
        return flight_report(options);
    window_cfg_t window = {"2NN3D Spaceship", FLIGHT_WIDTH_PX, FLIGHT_HEIGHT_PX, false};
    if (window_create(&game->window, window) != WINDOW_OK) {
        fprintf(stderr, "Spaceship window failed. %s\n", window_last_error());
        return GAME_ERR;
    }
    ship_status_t setup = flight_setup(game);
    if (setup != SHIP_OK)
        return flight_report(setup);
    if (window_watch_context(game->window, flight_context, game) != WINDOW_OK) {
        fputs("Spaceship could not watch the graphics context.\n", stderr);
        return GAME_ERR;
    }
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), host_base_path(), "assets/switch.wav") != PATH_OK ||
        audio_sound_create(&game->camera_cue, path) != AUDIO_OK)
        fputs("Spaceship camera audio unavailable.\n", stderr);
    game->last_ns = host_ticks_ns();
#ifndef __EMSCRIPTEN__
    if (runner_requested())
        return flight_report(flight_register(game));
#endif
    return GAME_OK;
}

input_t *game_input(game_t *game)
{
    return game ? &game->input : NULL;
}

game_status_t game_frame(game_t *game)
{
    assert(game);
    if (game->input.quit || input_is_pressed(&game->input, SHIP_QUIT))
        return game->self_test ? GAME_ERR : GAME_DONE;
    int32_t width_px = 0;
    int32_t height_px = 0;
    window_drawable_size(game->window, &width_px, &height_px);
    uint64_t now = host_ticks_ns();
    float elapsed = (float)((double)(now - game->last_ns) * FLIGHT_NS_TO_S);
    game->last_ns = now;
    if (width_px <= 0 || height_px <= 0 || elapsed > FLIGHT_CUT_S || game->input.interrupted)
        game->reset_history = true;
    if (!game->self_test && game->input.interrupted) {
        elapsed = 0;
        flight_cancel_input(&game->controller);
    }
    if (width_px <= 0 || height_px <= 0) {
        input_interrupt(&game->input);
        flight_cancel_input(&game->controller);
        return GAME_OK;
    }
    if ((game->monochrome || game->split) && !render_post_is_live(&game->grayscale)) {
        render_status_t status = render_post_poll(&game->grayscale);
        if (status == RENDER_PENDING)
            return GAME_OK;
        if (status != RENDER_OK) {
            fputs("Spaceship grayscale shader failed.\n", stderr);
            return GAME_ERR;
        }
    }
    if (game->self_test || !game->input.suspended) {
        ship_status_t frame = ship_frame(game, elapsed);
        if (frame != SHIP_OK)
            return flight_report(frame);
    }
    return flight_present(game, width_px, height_px);
}

void game_destroy(game_t *game)
{
    if (!game)
        return;
    audio_sound_destroy(game->camera_cue);
#ifndef __EMSCRIPTEN__
    if (game->renderer_ready)
        reload_deinit(&game->edits);
#endif
    flight_context(game, false);
#ifndef __EMSCRIPTEN__
    spaceship_wings_deinit(&game->wings);
#endif
    window_destroy(game->window);
    free(game->commands);
    free(game->lamps);
    free(game->signals);
    free(game->course.depth);
    free(game);
}

static game_status_t flight_report(ship_status_t status)
{
    if (status == SHIP_OK)
        return GAME_OK;
    assert((size_t)status < sizeof(SHIP_ERRORS) / sizeof(*SHIP_ERRORS) && SHIP_ERRORS[status]);
    fprintf(stderr, "Spaceship %s.\n", SHIP_ERRORS[status]);
    return GAME_ERR;
}

static void flight_usage(void)
{
    fputs("Usage: spaceship [--grayscale | --compare-grayscale | --commands "
          "| --gate-lights | --exhaust | --lacquer | --occlusion | --adaptive | --temporal "
          "| --motion-vectors | --supersample | --adaptive-temporal | --beacons "
          "| --specialize-materials | --calibrate "
#ifdef SPACESHIP_WEB_CHART
          "| --chart-gl | --chart-gpu "
#endif
#ifdef NN3D_DRAW_TRACE
          "| --profile-draws "
#endif
          "| --preview (desktop) | --wing-morph (desktop)] [--self-test]\n", stderr);
    fputs(FLIGHT_EXTRA_USAGE, stderr);
}

#ifdef SPACESHIP_TESTS
static ship_status_t flight_scenario(game_t *game, const char *option)
{
    assert(game && option && game->self_test);
    if (!scenario_select(&game->scenario, option))
        return SHIP_ERR_OPTION;
    game->expect_peer = game->scenario == SCENARIO_MULTIPLAYER;
    game->test_frames = game->scenario == SCENARIO_FLIGHT ?
                        SCENARIO_RESET_FRAME + 1 + FLIGHT_TEST_FRAMES : 1;
    return SHIP_OK;
}
#endif

static ship_status_t flight_options(game_t *game, int argc, char **argv)
{
    assert(game);
    if (argc > FLIGHT_MAX_ARGS || (runner_requested() && argc > 1))
        return SHIP_ERR_OPTION;
    game->filtered = FLIGHT_LIGHT.shadow.filtered;
    game->self_test = argc > 1 && strcmp(argv[argc - 1], "--self-test") == 0;
    game->test_frames = FLIGHT_TEST_FRAMES;
    int32_t options = argc - 1 - (int32_t)game->self_test;
    if (options != 1)
        return options <= 0 ? SHIP_OK : SHIP_ERR_OPTION;
    if (strcmp(argv[1], "--commands") == 0) {
        game->commands = calloc(1, sizeof(*game->commands));
        return game->commands ? SHIP_OK : SHIP_ERR_ALLOC;
    }
    game->course.lacquer = strcmp(argv[1], "--lacquer") == 0;
    if (game->course.lacquer)
        return SHIP_OK;
    bool both = strcmp(argv[1], "--adaptive-temporal") == 0;
    game->supersample = strcmp(argv[1], "--supersample") == 0;
    game->motion_vectors = game->supersample || strcmp(argv[1], "--motion-vectors") == 0;
    game->temporal = both || game->motion_vectors || strcmp(argv[1], "--temporal") == 0;
    if (both || strcmp(argv[1], "--adaptive") == 0)
        return quality_init(&game->resolution, FLIGHT_BUDGET) == QUALITY_OK ?
               SHIP_OK : SHIP_ERR_QUALITY;
    game->atmosphere = strcmp(argv[1], "--atmosphere") == 0;
    if (game->atmosphere)
        return SHIP_OK;
    if (game->temporal)
        return SHIP_OK;
    ship_status_t status = flight_effect_option(game, argv[1]);
#ifdef SPACESHIP_TESTS
    if (status == SHIP_ERR_OPTION && game->self_test)
        return flight_scenario(game, argv[1]);
#endif
    return status;
}

static ship_status_t flight_effect_option(game_t *game, const char *option)
{
    assert(game && option);
    game->clustered = strcmp(option, "--clustered") == 0;
    if (game->clustered || strcmp(option, "--gate-lights") == 0) {
        game->lamps = calloc(FLIGHT_LAMPS, sizeof(*game->lamps));
        return game->lamps ? SHIP_OK : SHIP_ERR_ALLOC;
    }
    if (strcmp(option, "--depth-pyramid") == 0) {
        game->course.depth = calloc(1, sizeof(*game->course.depth));
        return game->course.depth ? SHIP_OK : SHIP_ERR_DEPTH_ALLOC;
    }
#ifndef NN3D_NO_INSTANCES
    if (strcmp(option, "--signal-colors") == 0) {
        game->signals = calloc(1, sizeof(*game->signals));
        return game->signals ? SHIP_OK : SHIP_ERR_SIGNAL_ALLOC;
    }
#endif
    return flight_display_mode(game, option) ? SHIP_OK : SHIP_ERR_OPTION;
}

static bool flight_display_mode(game_t *game, const char *option)
{
    assert(game && option);
    game->calibrate = strcmp(option, "--calibrate") == 0;
    if (game->calibrate)
        return true;
#ifdef SPACESHIP_WEB_CHART
    game->gpu_chart = strcmp(option, "--chart-gpu") == 0;
    game->show_chart = game->gpu_chart || strcmp(option, "--chart-gl") == 0;
    if (game->show_chart)
        return true;
#endif
#ifdef NN3D_DRAW_TRACE
    game->profile_draws = strcmp(option, "--profile-draws") == 0;
    if (game->profile_draws)
        return true;
#endif
#ifndef __EMSCRIPTEN__
    game->preview = strcmp(option, "--preview") == 0;
    game->wings.enabled = strcmp(option, "--wing-morph") == 0;
    if (game->preview || game->wings.enabled)
        return true;
#endif
    game->jets = strcmp(option, "--exhaust") == 0;
    game->occlusion = strcmp(option, "--occlusion") == 0;
    game->specialize_materials = strcmp(option, "--specialize-materials") == 0;
    game->monochrome = strcmp(option, "--grayscale") == 0;
    game->split = strcmp(option, "--compare-grayscale") == 0;
    game->beacons = strcmp(option, "--beacons") == 0;
    return game->occlusion || game->specialize_materials || game->monochrome || game->split ||
           game->beacons || game->jets;
}

#ifndef __EMSCRIPTEN__
static ship_status_t flight_register(game_t *game)
{
    assert(game && game->window);
    static const runner_callbacks_t callbacks = {
        .step = flight_replay_step, .draw = flight_replay_draw, .hash = flight_replay_hash
    };
    static runner_setting_t settings[] = {
        {.name = "filtered_shadows_at_start", .boolean = true},
        {.name = "grayscale", .boolean = true}
    };
    settings[0].value = game->filtered;
    settings[1].value = game->monochrome;
    return runner_configure((runner_config_t){
        .window = game->window, .stats = &game->renderer.stats, .callbacks = &callbacks,
        .scene = "assets/route.txt", .inventory = "spaceship-replay-assets.txt",
        .settings = settings, .setting_count = sizeof(settings) / sizeof(settings[0]),
        .simulation_hz = SPACESHIP_PILOT_HZ, .inspect = true
    }) == RUNNER_OK ? SHIP_OK : SHIP_ERR_REPLAY;
}

static bool flight_replay_step(game_t *game, float elapsed_s, replay_look_t look)
{
    assert(game);
    if (elapsed_s != SHIP_CLOCK.step_s || look.yaw_rad != 0 || look.pitch_rad != 0)
        return false;
    if (flight_report(flight_controls(game, &game->input, elapsed_s)) != GAME_OK)
        return false;
    flight_update_title(game);
    return true;
}

static bool flight_replay_draw(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game);
    return flight_report(flight_draw(game, width_px, height_px)) == GAME_OK;
}

static bool flight_replay_hash(game_t *game, uint64_t *out)
{
    assert(game && out);
    static const uint64_t offset = UINT64_C(14695981039346656037);
    const spaceship_pilot_t *pilot = &game->pilot;
    physics_kinematic_t m = pilot->state.motion;
    const float fields[] = {
        m.position.x, m.position.y, m.position.z, m.yaw_rad, m.pitch_rad, m.speed_mps,
        m.vertical_mps, pilot->state.roll_rad, (float)pilot->run.next, (float)pilot->run.gate_s,
        (float)pilot->run.elapsed_s, (float)pilot->wide, (float)game->filtered,
        game->course.wind.fullness, game->course.wind.remaining_s
    };
    uint64_t hash = offset;
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
        hash = replay_hash_float(hash, fields[i]);
    *out = hash;
    return true;
}
#endif

static ship_status_t flight_grayscale(render_post_t *post)
{
    enum { FLIGHT_SHADER_BYTES = 4096 };
    assert(post);
    char path[PATH_BYTES];
    char source[FLIGHT_SHADER_BYTES];
    size_t bytes = 0;
    if (path_join(path, sizeof(path), host_base_path(), "assets/grayscale.frag") != PATH_OK)
        return SHIP_ERR_ASSET;
    if (host_read_file(source, &bytes, sizeof(source) - 1, path) != HOST_OK || !bytes ||
        memchr(source, 0, bytes))
        return SHIP_ERR_SHADER;
    source[bytes] = 0;
    return render_post_submit(post, source) == RENDER_OK ? SHIP_OK : SHIP_ERR_POST;
}

#ifndef __EMSCRIPTEN__
static ship_status_t flight_reload(game_t *game)
{
    assert(game && game->preview);
    char material[PATH_BYTES] = {0};
    char obj[PATH_BYTES] = {0};
    char fragment[PATH_BYTES] = {0};
    const char *base = host_base_path();
    if (path_join(material, sizeof(material), base, "assets/hull.material") != PATH_OK ||
        path_join(obj, sizeof(obj), base, "assets/meshes/hull.obj") != PATH_OK ||
        path_join(fragment, sizeof(fragment), base, "assets/preview.frag") != PATH_OK) {
        fputs("Preview unchanged. Invalid asset path.\n", stderr);
        return game->self_test ? SHIP_ERR_ASSET : SHIP_OK;
    }
    reload_paths_t paths = {.material = material, .obj = obj, .fragment = fragment};
    reload_status_t status = reload_files(&game->edits, paths);
    if (status == RELOAD_OK) {
        puts("Loaded hull, material and post effect.");
        return SHIP_OK;
    }
    fprintf(stderr, "Preview unchanged. Reload status %d. Retry with F5.\n", status);
    return game->self_test ? SHIP_ERR_PREVIEW : SHIP_OK;
}

static ship_status_t flight_hull(game_t *game, render_pass_t *pass)
{
    assert(game && pass);
    scene_t *display = &game->view.display;
    if (game->wings.enabled) {
        pass->env.shadow.cache_revision = 0;
        float speed = game->pilot.state.motion.speed_mps;
        return spaceship_wings_present(&game->wings, display, &game->course, speed) ?
               SHIP_OK : SHIP_ERR_WINGS;
    }
    if (!game->preview || !render_post_is_live(&game->edits.post))
        return SHIP_OK;
    size_t ship = game->course.ship;
    if (scene_set_drawable(display, ship, game->edits.mesh, game->course.white) != SCENE_OK ||
        scene_set_material(display, ship, game->edits.material) != SCENE_OK)
        return SHIP_ERR_HULL;
    pass->post = &game->edits.post;
    pass->time_s = game->preview_s;
    return SHIP_OK;
}
#endif

static bool flight_context(void *user, bool restored)
{
    assert(user);
    game_t *game = user;
    input_interrupt(&game->input);
    flight_cancel_input(&game->controller);
    if (!restored) {
        if (game->renderer_ready) {
#ifdef SPACESHIP_WEB_CHART
            web_inset_deinit(&game->chart);
#endif
            particle_gpu_destroy(game->exhaust);
            game->exhaust = NULL;
#ifndef __EMSCRIPTEN__
            gltf_gpu_destroy(game->wings.gpu);
            game->wings.gpu = NULL;
#endif
#ifndef NN3D_NO_INSTANCES
            if (game->signals)
                render_tints_deinit(&game->signals->tints);
#endif
            render_post_deinit(&game->comparison);
            render_post_deinit(&game->grayscale);
            spaceship_course_deinit(&game->course);
            render_deinit(&game->renderer);
            game->renderer_ready = false;
        }
        return true;
    }
    windsock_t wind = game->course.wind;
    return flight_report(flight_graphics(game, &wind)) == GAME_OK;
}

static ship_status_t flight_graphics(game_t *game, const windsock_t *saved)
{
    assert(game);
    if (render_init(&game->renderer) != RENDER_OK)
        return SHIP_ERR_RENDERER;
    game->renderer_ready = true;
#ifdef SPACESHIP_WEB_CHART
    if (game->show_chart && !chart_init(&game->chart, game->gpu_chart))
        return SHIP_ERR_RENDERER;
#endif
#ifdef NN3D_DRAW_TRACE
    game->renderer.trace.enabled = game->profile_draws;
#endif
    game->reset_history = true;
    render_pass_t features = {
        .env = FLIGHT_LIGHT, .temporal = game->temporal, .motion_vectors = game->motion_vectors,
        .supersample = game->supersample,
        .specialize_materials = game->specialize_materials,
        .batch_count = game->signals ? 1 : 0,
        .local_lights = {.count = game->lamps ? FLIGHT_LAMPS : 0}
    };
    if (render_prepare(&game->renderer, &features) != RENDER_OK)
        return SHIP_ERR_PREPARE;
    if (game->jets && particle_gpu_create(&game->exhaust, FLIGHT_JETS) != PARTICLE_GPU_OK)
        return SHIP_ERR_EXHAUST;
    if (game->self_test &&
        render_post_is_live(&game->renderer.temporal.resolve) != game->temporal)
        return SHIP_ERR_TEMPORAL;
    ship_status_t status = flight_effects(game);
    if (status != SHIP_OK)
        return status;
    draw_occluder_t *face = game->occlusion ? &game->face : NULL;
    ship_course_status_t course = spaceship_course_init(&game->course, face);
    if (course == SHIP_COURSE_ERR_DEPTH_CAPTURE)
        return SHIP_ERR_DEPTH_CAPTURE;
    if (course != SHIP_COURSE_OK)
        return SHIP_ERR_COURSE;
    return flight_scene(game, saved);
}

static ship_status_t flight_effects(game_t *game)
{
    assert(game && game->renderer_ready);
#ifndef __EMSCRIPTEN__
    if (game->wings.enabled && gltf_gpu_create(&game->wings.gpu, game->wings.asset) != GLTF_OK)
        return SHIP_ERR_WINGS;
    if (game->preview) {
        ship_status_t status = flight_reload(game);
        if (status != SHIP_OK)
            return status;
    }
#endif
    if (game->monochrome || game->split) {
        ship_status_t status = flight_grayscale(&game->grayscale);
        if (status != SHIP_OK)
            return status;
    }
    if (game->split && render_post_init(&game->comparison, FLIGHT_COMPARE) != RENDER_OK)
        return SHIP_ERR_POST;
    return SHIP_OK;
}

static ship_status_t flight_lamps(game_t *game)
{
    static const vec3_t offsets[FLIGHT_LAMPS_PER_GATE] = {
        {-7, 0, 2}, {7, 0, 2}, {0, -7, 2}, {0, 7, 2},
        {-7, 0, -2}, {7, 0, -2}, {0, -7, -2}, {0, 7, -2}
    };
    static const light_t lamp = {
        .color = {0.12f, 0.55f, 1}, .intensity = 12, .range_m = 12
    };
    assert(game && game->lamps);
    /* The route stays in simulation coordinates. Track any shift of the displayed roots. */
    const scene_t *display = &game->view.display;
    size_t origin = NN_NONE;
    vec3_t shift = {0};
    if (scene_resolve_ref(display, &origin, game->lamp_origin) != SCENE_OK ||
        scene_world_position(display, &shift, origin) != SCENE_OK)
        return SHIP_ERR_LAMPS;
    for (size_t i = 0; i < SPACESHIP_GATE_COUNT; ++i) {
        vec3_t center = vec_add(game->course.route.records[i].center, shift);
        for (size_t j = 0; j < FLIGHT_LAMPS_PER_GATE; ++j) {
            light_t *light = &game->lamps[i * FLIGHT_LAMPS_PER_GATE + j];
            *light = lamp;
            light->position = vec_add(center, offsets[j]);
        }
    }
    return SHIP_OK;
}

static ship_status_t flight_setup(game_t *game)
{
    assert(game);
#ifndef __EMSCRIPTEN__
    if (game->wings.enabled && !spaceship_wings_init(&game->wings))
        return SHIP_ERR_WINGS;
#endif
    spaceship_pilot_reset(&game->pilot);
    if (input_init(&game->input, SHIP_MAP) != INPUT_OK)
        return SHIP_ERR_INPUT;
    if (flight_init(&game->controller, &SHIP_FLIGHT) != FLIGHT_OK)
        return SHIP_ERR_CONTROLLER;
    if (timestep_init(&game->clock, SHIP_CLOCK) != TIMESTEP_OK)
        return SHIP_ERR_CLOCK;
    return flight_graphics(game, NULL);
}

static ship_status_t flight_snap(game_t *game)
{
    assert(game);
    return spaceship_view_snap(&game->view, &game->course, &game->pilot) == VIEW_OK ?
           SHIP_OK : SHIP_ERR_VIEW;
}

static ship_status_t flight_scene(game_t *game, const windsock_t *saved)
{
    assert(game);
    if (spaceship_view_init(&game->view) != VIEW_OK)
        return SHIP_ERR_VIEW;
    scene_t *scene = &game->view.scene;
    ship_course_status_t course = spaceship_course_place(&game->course, scene);
    if (course == SHIP_COURSE_ERR_DEPTH_BIND)
        return SHIP_ERR_DEPTH_BIND;
    if (course != SHIP_COURSE_OK)
        return SHIP_ERR_SCENE;
    if (game->beacons && spaceship_course_beacons(&game->course, scene) != SHIP_COURSE_OK)
        return SHIP_ERR_BEACONS;
    if (saved)
        game->course.wind = *saved;
    size_t origin = NN_NONE;
    if (game->lamps && (scene_add(scene, &origin, NN_NONE) != SCENE_OK ||
                        scene_capture_ref(scene, &game->lamp_origin, origin) != SCENE_OK))
        return SHIP_ERR_LAMPS;
    if (game->occlusion &&
        scene_capture_ref(scene, &game->face.node, game->course.ship) != SCENE_OK)
        return SHIP_ERR_FACE;
    return flight_snap(game);
}

#ifdef SPACESHIP_TESTS
static ship_status_t flight_scenario_pose(game_t *game)
{
    assert(game && game->self_test);
    if (!spaceship_wind(&game->course.wind, &game->pilot.state, SHIP_CLOCK.step_s))
        return SHIP_ERR_WIND;
    return flight_snap(game);
}
#endif

static ship_status_t ship_frame(game_t *game, float elapsed)
{
    assert(game);
    input_t scripted = {.map = SHIP_MAP};
    const input_t *input = &game->input;
    if (game->self_test) {
#ifdef SPACESHIP_TESTS
        if (game->frames == 0 &&
            !scenario_simulate(game->scenario, &game->pilot, &game->course, &game->view.scene))
            return SHIP_ERR_SCENARIO;
        if (game->scenario == SCENARIO_MULTIPLAYER || game->scenario == SCENARIO_REWIND) {
            return flight_scenario_pose(game);
        }
        scenario_input(game->scenario, game->frames, &scripted);
        if (game->preview && game->frames == 1)
            input_feed_key(&scripted, INPUT_KEY_F5, true);
#endif
        input_feed_key(&scripted, INPUT_KEY_W, true);
        elapsed = 1.0f / (float)FLIGHT_TEST_HZ;
        input = &scripted;
    }
#ifndef __EMSCRIPTEN__
    if (game->wings.enabled)
        game->wings.time_s += elapsed;
#endif
    return flight_controls(game, input, elapsed);
}

static ship_status_t flight_controls(game_t *game, const input_t *input, float elapsed)
{
    assert(game && input);
#ifndef __EMSCRIPTEN__
    if (game->preview)
        game->preview_s += elapsed;
    if (game->preview && input_is_pressed(input, SHIP_RELOAD)) {
        ship_status_t status = flight_reload(game);
        if (status != SHIP_OK)
            return status;
    }
#endif
    bool wide = game->pilot.wide;
    if (input_is_pressed(input, SHIP_FILTER))
        game->filtered = !game->filtered;
    if (input_is_pressed(input, SHIP_RESET)) {
        game->exhaust_s = 0;
        game->reset_history = true;
        flight_reset(&game->controller);
        spaceship_pilot_reset(&game->pilot);
        if (timestep_init(&game->clock, SHIP_CLOCK) != TIMESTEP_OK)
            return SHIP_ERR_CLOCK;
        return flight_scene(game, NULL);
    }
    if (input_is_pressed(input, SHIP_CAMERA)) {
        game->reset_history = true;
        game->pilot.wide = !wide;
    }
    windsock_t *wind = &game->course.wind;
    if (input_is_pressed(input, SHIP_GUST))
        windsock_gust(wind);
    ship_status_t step = flight_advance(game, input, elapsed);
    if (step != SHIP_OK)
        return step;
    if (wide != game->pilot.wide && !game->self_test)
        flight_play_cue(game);
    return SHIP_OK;
}

static void flight_play_cue(game_t *game)
{
    assert(game && !game->self_test);
    if (!game->camera_cue || audio_sound_play(game->camera_cue) == AUDIO_OK)
        return;
    fputs("Spaceship camera audio disabled after playback failure.\n", stderr);
    audio_sound_destroy(game->camera_cue);
    game->camera_cue = NULL;
}

static ship_status_t flight_advance(game_t *game, const input_t *input, float elapsed)
{
    assert(game && input);
    flight_t *controller = &game->controller;
    if (spaceship_latch(controller, input, elapsed) != PILOT_OK)
        return SHIP_ERR_COMMAND;
    size_t steps = 0;
    if (timestep_advance(&game->clock, &steps, elapsed) != TIMESTEP_OK)
        return SHIP_ERR_CLOCK;
    for (size_t i = 0; i < steps; ++i) {
        if (spaceship_view_step(&game->view, &game->course, &game->pilot, controller) != VIEW_OK)
            return SHIP_ERR_STEP;
    }
    if (game->jets)
        game->exhaust_s += (double)steps * SHIP_CLOCK.step_s;
    return SHIP_OK;
}

static void flight_update_title(game_t *game)
{
    assert(game);
    int32_t speed = (int32_t)game->pilot.state.motion.speed_mps;
    size_t gate = game->pilot.run.next;
    if (game->title_ready && speed == game->title_speed && gate == game->title_gate)
        return;
    char title[FLIGHT_TITLE_BYTES];
    int bytes = snprintf(title, sizeof(title), "2NN3D Spaceship  %" PRId32 " m/s  Gates %zu/%d",
                         speed, gate, SPACESHIP_GATE_COUNT);
    if (bytes < 0 || (size_t)bytes >= sizeof(title))
        return;
    window_set_title(game->window, title);
    game->title_speed = speed;
    game->title_gate = gate;
    game->title_ready = true;
}

static ship_status_t flight_exhaust(game_t *game)
{
    assert(game && game->exhaust);
    mat4_t hull = mat_identity();
    if (scene_world(&game->view.display, &hull, game->course.ship) != SCENE_OK)
        return SHIP_ERR_HULL;
    particle_jet_t jets[FLIGHT_JETS] = {0};
    for (size_t i = 0; i < FLIGHT_JETS; ++i) {
        jets[i] = FLIGHT_JET;
        jets[i].world = mat_mul(hull, mat_translate(FLIGHT_NOZZLES[i]));
        jets[i].time_s = game->exhaust_s + game->clock.accumulator_s;
    }
    if (particle_gpu_set(game->exhaust, jets, FLIGHT_JETS) != PARTICLE_GPU_OK)
        return SHIP_ERR_EXHAUST;
    return SHIP_OK;
}

static float flight_row_time(const game_t *game, float alpha)
{
    assert(game);
    if (!game->beacons)
        return 0;
    float time_s = (float)game->pilot.run.elapsed_s;
    if (time_s > 0 && game->pilot.run.next < SPACESHIP_GATE_COUNT)
        time_s -= (1 - alpha) * SHIP_CLOCK.step_s;
    return time_s;
}

static game_status_t flight_present(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game);
    assert(width_px > 0 && height_px > 0);
    flight_update_title(game);
    ship_status_t status = flight_draw(game, width_px, height_px);
    if (status != SHIP_OK)
        return flight_report(status);
    if (game->self_test)
        ++game->frames;
    bool done = game->self_test && game->frames == game->test_frames;
    if (done) {
        status = flight_check(game, width_px, height_px);
        if (status != SHIP_OK)
            return flight_report(status);
    }
    window_swap(game->window);
    return done ? GAME_DONE : GAME_OK;
}

static ship_status_t flight_draw(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game);
    spaceship_frame_t frame = {&game->controller, timestep_alpha(&game->clock)};
    if (spaceship_view_present(&game->view, &game->course, &game->pilot, frame) != VIEW_OK)
        return SHIP_ERR_VIEW;
    if (game->lamps)
        SHIP_TRY(flight_lamps(game));
    if (game->exhaust)
        SHIP_TRY(flight_exhaust(game));
    const render_stage_t stages[] = {
        {.program = &game->grayscale, .divisor = 1},
        {.program = &game->comparison, .input = RENDER_DISPLAY, .divisor = 1, .secondary = 1}
    };
    render_pass_t pass = {
        .commands = game->commands, .supersample = game->supersample,
        .stages = stages, .stage_count = game->split ? sizeof(stages) / sizeof(*stages) : 0,
        .scene = &game->view.display, .camera = &game->view.camera, .env = FLIGHT_LIGHT,
        .local_lights = {.lights = game->lamps, .count = game->lamps ? FLIGHT_LAMPS : 0},
        .particles = game->exhaust, .depth_pyramid = game->course.depth,
        .clustered_lights = game->clustered,
        .post = game->monochrome ? &game->grayscale : NULL, .motion_vectors = game->motion_vectors,
        .specialize_materials = game->specialize_materials, .temporal = game->temporal,
        .occluder = game->occlusion ? &game->face : NULL, .reset_history = game->reset_history,
        .time_s = flight_row_time(game, frame.alpha), .width_px = width_px, .height_px = height_px
    };
    daylight_t day = {0};
    SHIP_TRY(flight_prepare_pass(game, &pass, &day));
    SHIP_TRY(flight_compose(game, &pass));
#ifdef SPACESHIP_TESTS
    if (game->scenario == SCENARIO_FLIGHT &&
        !scenario_check(game->frames, &game->pilot, &game->course, &pass)) {
        fprintf(stderr, "Spaceship manoeuvre failed on frame %zu.\n", game->frames);
        return SHIP_ERR_SCENARIO;
    }
#endif
    return game->self_test ? SHIP_OK : flight_inspect(game, &pass);
}

static ship_status_t flight_inspect(game_t *game, const render_pass_t *pass)
{
    assert(game && pass);
    const input_t *input = &game->input;
    if (input_is_pressed(input, SHIP_INSPECT))
        game->inspecting = !game->inspecting;
    if (!game->inspecting)
        return SHIP_OK;
    inspector_step_t step = INSPECTOR_STAY;
    if (input_is_pressed(input, SHIP_NEXT))
        step = INSPECTOR_NEXT;
    if (input_is_pressed(input, SHIP_PREVIOUS))
        step = INSPECTOR_PREVIOUS;
    render_status_t status = render_draw_inspector(&game->renderer, &game->inspector, pass, step);
    return status == RENDER_OK ? SHIP_OK : SHIP_ERR_INSPECTION;
}

static ship_status_t flight_lighting(const game_t *game, render_pass_t *pass, daylight_t *day)
{
    assert(game && pass && pass->scene && pass->camera && day);
    if (scene_world_position(pass->scene, &pass->env.shadow.center, game->course.ship) != SCENE_OK)
        return SHIP_ERR_SHADOW;
    pass->env.shadow.filtered = game->filtered;
    if (!game->atmosphere)
        return SHIP_OK;
    size_t node = NN_NONE;
    vec3_t eye = {0};
    if (scene_resolve_ref(pass->scene, &node, pass->camera->node) != SCENE_OK ||
        scene_world_position(pass->scene, &eye, node) != SCENE_OK)
        return SHIP_ERR_VIEW;
    daylight_atmosphere_t air = {
        .direction = vec_normalize(FLIGHT_SUN),
        .altitude_m = vec_clampf(eye.y, 0, FLIGHT_ATMOSPHERE_TOP_M),
        .aerosol_depth = FLIGHT_AEROSOL_DEPTH, .intensity = FLIGHT_SOLAR_INTENSITY
    };
    if (daylight_atmosphere(day, air) != DAYLIGHT_OK)
        return SHIP_ERR_SKY;
    pass->daylight = day;
    return SHIP_OK;
}

static ship_status_t flight_prepare_pass(game_t *game, render_pass_t *pass, daylight_t *day)
{
    assert(game && pass && day);
    SHIP_TRY(flight_lighting(game, pass, day));
#ifndef NN3D_NO_INSTANCES
    if (game->signals && !spaceship_signals_bind(game->signals, &game->course, &game->pilot, pass))
        return SHIP_ERR_SIGNAL_BIND;
#endif
#ifndef __EMSCRIPTEN__
    SHIP_TRY(flight_hull(game, pass));
    pass->measure_gpu = runner_requested();
#endif
    return SHIP_OK;
}

static ship_status_t flight_compose(game_t *game, const render_pass_t *pass)
{
    assert(game && pass);
    hud_view_t hud = {pass->width_px, pass->height_px, window_display_scale(game->window)};
    if (game->calibrate) {
        flight_picture_t picture = {.game = game, .pass = pass, .hud = hud};
        flight_calibrate(&picture);
    }
    SHIP_TRY(flight_render(game, pass));
    return flight_hud(game, hud);
}

static ship_status_t flight_render(game_t *game, const render_pass_t *pass)
{
    assert(game && pass);
    game->reset_history = false;
    bool paused = !game->self_test && game->input.suspended;
    if (render_draw_adaptive(&game->renderer, pass, &game->resolution, paused) != RENDER_OK)
        return SHIP_ERR_DRAW;
#ifdef NN3D_DRAW_TRACE
    flight_profile(&game->renderer.trace);
#endif
    if (!game->commands || !game->self_test || game->frames != 0)
        return SHIP_OK;
    uint64_t before = game->commands->replays;
    if (render_draw_adaptive(&game->renderer, pass, &game->resolution, paused) != RENDER_OK)
        return SHIP_ERR_DRAW;
    return game->commands->replays == before + 1 ? SHIP_OK : SHIP_ERR_COMMANDS;
}

static bool flight_trial(void *context)
{
    const flight_picture_t *picture = context;
    assert(picture && picture->game && picture->pass);
    return flight_render(picture->game, picture->pass) == SHIP_OK &&
           flight_hud(picture->game, picture->hud) == SHIP_OK;
}

static void flight_calibrate(flight_picture_t *picture)
{
    static const char *const paths[] = {"default", "single instance", "reuse lines"};
    assert(picture && picture->game && picture->pass);
    game_t *game = picture->game;
    render_calibration_t frame = {
        .width_px = picture->pass->width_px, .height_px = picture->pass->height_px,
        .draw = flight_trial, .context = picture
    };
    game->calibrate = false;
    calibration_report_t report;
    calibration_path_t path = render_calibrate(&game->renderer, &frame, &report);
    printf("Calibration selected %s. Matched %u/%d frames in %" PRIu64 " ns.\n",
           paths[path], report.matched_frames, CALIBRATION_FRAMES, report.duration_ns);
    if (game->self_test && report.matched_frames == CALIBRATION_FRAMES) {
        for (size_t i = 0; i < CALIBRATION_PATHS; i++) {
            printf("%s (ns)", paths[i]);
            for (size_t j = 0; j < CALIBRATION_ROUNDS; j++)
                printf(" %" PRIu64, report.elapsed_ns[i][j]);
            putchar('\n');
        }
    }
    game->last_ns = host_ticks_ns();
}

static ship_status_t flight_hud(game_t *game, hud_view_t view)
{
    static const hud_text_style_t style = {18, 18, 2, {1, 1, 1}};
    char line[FLIGHT_TITLE_BYTES];
    assert(game);
    const char *gust = windsock_label(&game->course.wind);
    const char *filter = game->filtered ? "FILTERED" : "NEAREST";
    int bytes = snprintf(line, sizeof(line), "%" PRId32 " M/S  GATES %zu/%d  %s",
                         (int32_t)game->pilot.state.motion.speed_mps, game->pilot.run.next,
                         SPACESHIP_GATE_COUNT,
                         gust ? gust : filter);
    if (bytes <= 0 || (size_t)bytes >= sizeof(line))
        return SHIP_ERR_INSTRUMENTS;
    if (game->resolution.budget_ns || game->temporal) {
        size_t room = sizeof(line) - (size_t)bytes;
        const render_target_t *scene = &game->renderer.scene_target;
        const char *mode = game->temporal ? "TAA " : "";
        int extra = snprintf(line + bytes, room, "  %s%s%" PRId32 "X%" PRId32,
                             game->resolution.budget_ns ? "AUTO " : "",
                             game->supersample ? "TAA16 " : mode,
                             scene->width_px, scene->height_px);
        if (extra <= 0 || (size_t)extra >= room)
            return SHIP_ERR_INSTRUMENTS;
    }
#ifdef SPACESHIP_WEB_CHART
    if (game->show_chart && view.width_px >= CHART_MIN_VIEW_PX &&
        view.height_px >= CHART_MIN_VIEW_PX) {
        if (!chart_present(&game->chart, &game->course, &game->view.display, &game->pilot) ||
            !chart_label(&game->renderer, view, &game->course.route, &game->pilot))
            return SHIP_ERR_HUD;
    }
#endif
    if (render_draw_hud_text(&game->renderer, view, line, style) != RENDER_OK)
        return SHIP_ERR_HUD;
    return SHIP_OK;
}

static ship_status_t flight_capture(const game_t *game, hud_view_t view)
{
    assert(game && view.width_px > 0 && view.height_px > 0);
    if ((size_t)view.width_px > SIZE_MAX / FLIGHT_RGBA / (size_t)view.height_px)
        return SHIP_ERR_ALLOC;
    size_t bytes = (size_t)view.width_px * (size_t)view.height_px * FLIGHT_RGBA;
    uint8_t *pixels = malloc(bytes);
    if (!pixels)
        return SHIP_ERR_ALLOC;
    ship_status_t status = SHIP_ERR_CAPTURE;
    if (window_display_scale(NULL) == 1 && view.scale > 0 &&
        render_read_rgba(pixels, view.width_px, view.height_px) == RENDER_OK)
        status = flight_picture(game, pixels, view);
    free(pixels);
    return status;
}

static ship_status_t flight_check(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game && width_px > 0 && height_px > 0);
    hud_view_t view = {width_px, height_px, window_display_scale(game->window)};
    ship_status_t image = flight_capture(game, view);
    bool device_ok = render_device_is_ok();
    uint64_t draws = game->renderer.stats.draw_calls;
    if (game->specialize_materials && (!game->renderer.mesh_program ||
        game->renderer.mesh_program != game->renderer.scalar_ggx.mesh.shader.program)) {
        return SHIP_ERR_MATERIAL;
    }
    if (game->beacons)
        SHIP_TRY(flight_check_beacons(&game->renderer.stats));
    physics_kinematic_t motion = game->pilot.state.motion;
    if (image != SHIP_OK || !device_ok || draws == 0 ||
        motion.speed_mps <= FLIGHT_TEST_MIN_SPEED_MPS ||
        motion.position.z >= -FLIGHT_TEST_MIN_TRAVEL_M) {
        fprintf(stderr, "Spaceship self-test failed. "
                "Hull %d, GL %d, draws %" PRIu64 ", speed %.2f, z %.2f.\n",
                (int)(image == SHIP_OK), (int)device_ok, draws,
                (double)motion.speed_mps, (double)motion.position.z);
        return image != SHIP_OK ? image : SHIP_ERR_SELF_TEST;
    }
    SHIP_TRY(flight_check_gates(game));
    puts("Spaceship self-test passed.");
    return SHIP_OK;
}

static ship_status_t flight_check_gates(const game_t *game)
{
    assert(game);
    if (game->lamps && !game->clustered) {
        const light_clusters_t *clusters = &game->renderer.light_clusters;
        uint64_t total = clusters->queries * FLIGHT_LAMPS;
        if (!clusters->candidates || clusters->candidates >= total)
            return SHIP_ERR_LIGHTS;
        printf("Gate lighting tested %" PRIu64 " of %" PRIu64 " candidates.\n",
               clusters->candidates, total);
    }
#ifndef NN3D_NO_INSTANCES
    if (game->signals && (!game->renderer.stats.instances_drawn ||
                          !spaceship_signals_check(game->signals, game->frames)))
        return SHIP_ERR_SIGNAL_CHECK;
#endif
    return SHIP_OK;
}

static ship_status_t flight_check_beacons(const perf_render_t *stats)
{
    assert(stats);
    printf("Beacon instances across passes %" PRIu64 ".\n", stats->instances_drawn);
    if (!stats->instances_drawn)
        return SHIP_ERR_INSTANCES;
    return stats->stream_bytes ? SHIP_ERR_STREAM : SHIP_OK;
}

static ship_status_t flight_picture(const game_t *game, const uint8_t *pixels, hud_view_t view)
{
    assert(game && pixels);
    size_t width = (size_t)view.width_px;
    if (game->monochrome && !flight_is_gray(pixels, width * (size_t)view.height_px))
        return SHIP_ERR_GRAYSCALE;
    flight_pixels_t counts = {.monochrome = game->monochrome, .atmosphere = game->atmosphere};
    for (int32_t y = 0; y < view.height_px; ++y) {
        const uint8_t *row = pixels + (size_t)y * width * FLIGHT_RGBA;
        size_t half = width / FLIGHT_HALF_DIV;
        if (game->split && !flight_is_gray(row + half * FLIGHT_RGBA, width - half))
            return SHIP_ERR_GRAYSCALE;
        flight_measure_row(&counts, row, view, y);
    }
    if (counts.hull >= FLIGHT_MIN_HULL_PIXELS && counts.sky >= width &&
        counts.hud >= FLIGHT_MIN_HUD_PIXELS &&
        (!game->expect_peer || counts.peer >= FLIGHT_MIN_HULL_PIXELS))
        return SHIP_OK;
    fprintf(stderr, "Spaceship pixels. Hull %zu, peer %zu, sky %zu, HUD %zu.\n",
            counts.hull, counts.peer, counts.sky, counts.hud);
    return SHIP_ERR_PIXELS;
}

static void flight_measure_row(flight_pixels_t *counts, const uint8_t *row, hud_view_t view,
                               int32_t y)
{
    assert(counts && row);
    int32_t margin = view.width_px / FLIGHT_CENTER_DIV;
    bool top = y >= view.height_px - view.height_px / FLIGHT_CENTER_DIV;
    bool hud = (float)(view.height_px - y) <= (float)FLIGHT_HUD_END_Y * view.scale;
    bool ships = y >= view.height_px / FLIGHT_CENTER_DIV && y <= view.height_px / FLIGHT_HALF_DIV;
    for (int32_t x = 0; x < view.width_px; ++x, row += FLIGHT_RGBA) {
        int32_t red = row[FLIGHT_RED];
        int32_t green = row[FLIGHT_GREEN];
        int32_t blue = row[FLIGHT_BLUE];
        if (hud && (float)x <= (float)FLIGHT_HUD_END_X * view.scale &&
            red > FLIGHT_HUD_WHITE && green > FLIGHT_HUD_WHITE && blue > FLIGHT_HUD_WHITE)
            ++counts->hud;
        bool sky = counts->atmosphere ? blue > red && blue > FLIGHT_HULL_BLUE_MIN
                                      : blue < FLIGHT_HULL_BLUE_MIN;
        if (top && sky)
            ++counts->sky;
        if (!ships || blue <= FLIGHT_HULL_BLUE_MIN)
            continue;
        if (red > green + FLIGHT_HULL_COLOR_DELTA && blue > green + FLIGHT_HULL_COLOR_DELTA)
            ++counts->peer;
        bool cyan = green > red + FLIGHT_HULL_COLOR_DELTA && blue > red + FLIGHT_HULL_COLOR_DELTA;
        if (x >= margin && x < view.width_px - margin && (cyan || counts->monochrome))
            ++counts->hull;
    }
}

static bool flight_is_gray(const uint8_t *pixels, size_t count)
{
    assert(pixels);
    for (size_t i = 0; i < count; ++i, pixels += FLIGHT_RGBA) {
        int32_t green = pixels[FLIGHT_GREEN];
        if (abs(pixels[FLIGHT_RED] - green) > 1 || abs(green - pixels[FLIGHT_BLUE]) > 1)
            return false;
    }
    return true;
}

#ifdef NN3D_DRAW_TRACE
static void flight_profile(render_trace_t *trace)
{
    enum { FLIGHT_REPORT_PERIOD = 120 };
    assert(trace);
    if (!trace->enabled)
        return;
    if (trace->frame != FLIGHT_TEST_FRAMES && trace->frame % FLIGHT_REPORT_PERIOD)
        return;
    render_trace_print(trace);
    trace->reset = true;
}
#endif
