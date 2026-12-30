/* game.c owns the playable flight, camera and scene presentation. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/audio.h"
#include "nn3d/game.h"
#include "nn3d/host.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d/runner.h"
#include "nn3d/reload.h"
#include "nn3d/quality.h"
#include "nn3d/window.h"

#include "view.h"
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

/* Adapt only the scene resolution. Retain the full display for output and HUD. */
static const uint8_t FLIGHT_SCALE[] = {
    [QUALITY_LOW] = 75, [QUALITY_BALANCED] = 88, [QUALITY_HIGH] = 100
};
static const quality_cfg_t FLIGHT_BUDGET = {
    .level = QUALITY_HIGH, .budget_ns = 6944444,
    .overload_percent = 75, .recovery_percent = 70
};
static const float FLIGHT_CUT_S = 0.25f;
static const double FLIGHT_NS_TO_S = 1e-9;
static const float FLIGHT_TEST_MIN_SPEED_MPS = 10;
static const float FLIGHT_TEST_MIN_TRAVEL_M = 2;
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
    size_t hull;
    size_t peer;
    size_t sky;
    size_t hud;
} flight_pixels_t;

struct game {
    renderer_t renderer;
    spaceship_view_t view;
    window_t *window;
    input_t input;
    spaceship_pilot_t pilot;
    flight_t controller;
    timestep_t clock;
    spaceship_course_t course;
    audio_sound_t *camera_cue;
    light_t *lamps;
    nn_ref_t lamp_origin;
    render_post_t grayscale;
    draw_occluder_t face;
    bool occlusion;
#ifndef __EMSCRIPTEN__
    bool preview;
    float preview_s;
    uint64_t preview_revision;
    reload_t edits;
#endif
    quality_t resolution;
    uint64_t previous_draw_ns;
    bool temporal;
    bool reset_history;
    bool filtered;
    bool monochrome;
    bool expect_peer;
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
};

/* Validate a single display or regression mode and an optional final --self-test. */
static bool flight_options(game_t *game, int argc, char **argv);

/* Apply one display mode or self-test scenario after stripping common options. */
static bool flight_mode(game_t *game, const char *mode);

/* Keep the first actual hull triangle only in the optional occlusion demo. */
static bool flight_occluder(game_t *game);

#ifndef __EMSCRIPTEN__
/* Register the fixed-step pilot and the same scene and HUD as interactive flight. */
static bool flight_register(game_t *game);

/* Replays record turn and tilt axes. Reject unsupported absolute camera angles. */
static bool flight_replay_step(game_t *game, float elapsed_s, replay_look_t look);

/* Hash a stable sequence of pilot fields without any struct padding. */
static bool flight_replay_hash(game_t *game, uint64_t *out);
#endif

/* Load and compile the optional grayscale effect from the game assets. */
static bool flight_grayscale(render_post_t *post);

/* Position two rows of cool approach lamps at each gate for the optional lights view. */
static bool flight_lamps(game_t *game);

#ifndef __EMSCRIPTEN__
/* Replace development assets between frames. Failed edits leave the prior set live. */
static bool flight_reload(game_t *game);

/* Apply the current editable mesh and post effect to the display only. */
static bool flight_preview(game_t *game, render_pass_t *pass);
#endif

/* Release or recreate graphics without resetting the simulation or loading audio. */
static bool flight_context(void *user, bool restored);

/* Build the renderer and course with optional saved windsock motion. */
static bool flight_graphics(game_t *game, const windsock_t *saved);

/* Set up the scene, the chase eye and the input map. */
static bool flight_setup(game_t *game);

/* Rebuild the flight graph from the same uploaded meshes at launch or on reset. */
static bool flight_scene(game_t *game, const windsock_t *saved);

/* Read the input map and step the shared pilot, or drive fixed smoke input. */
static bool ship_frame(game_t *game, float elapsed);

/* Run the fixed steps from one frame's latched controls. */
static bool flight_advance(game_t *game, const input_t *input, float elapsed);

/* Drive the same pilot, airflow, shadow and camera controls during play and scripted flight. */
static bool flight_controls(game_t *game, const input_t *input, float elapsed);

/* Expose current speed and course progress in the native and browser title. */
static void flight_update_title(game_t *game);

/* Render the interpolated ship and its chase view. */
static bool flight_draw(game_t *game, int32_t width_px, int32_t height_px);

/* Select the next scene scale using fresh GPU and CPU work samples. */
static bool flight_render(game_t *game, render_pass_t *pass);

/* Overlay the flight instruments after the optional grayscale pass. */
static bool flight_hud(game_t *game, hud_view_t view);

/* Verify the visible ship, HUD and camera after the scripted frames. */
static bool flight_check(game_t *game, int32_t width_px, int32_t height_px);

/* Inspect the framebuffer in the ship and HUD regions and reject any colour in gray mode. */
static bool flight_picture(const game_t *game, const uint8_t *pixels, hud_view_t view);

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
        return GAME_ERR;
    *out_game = game;
    if (!flight_options(game, argc, argv)) {
        fputs("Run spaceship [--grayscale | --gate-lights | --occlusion | --preview (desktop) "
              "| --adaptive | --temporal | --adaptive-temporal] [--self-test].\n", stderr);
        return GAME_ERR;
    }
    window_cfg_t window = {"2NN3D Spaceship", FLIGHT_WIDTH_PX, FLIGHT_HEIGHT_PX, false};
    if (window_create(&game->window, window) != WINDOW_OK) {
        fprintf(stderr, "Spaceship window failed. %s\n", window_last_error());
        return GAME_ERR;
    }
    if (!flight_setup(game) ||
        window_watch_context(game->window, flight_context, game) != WINDOW_OK) {
        fputs("Spaceship course failed to initialize.\n", stderr);
        return GAME_ERR;
    }
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), host_base_path(), "assets/switch.wav") != PATH_OK ||
        audio_sound_create(&game->camera_cue, path) != AUDIO_OK)
        fputs("Spaceship camera audio unavailable.\n", stderr);
    game->last_ns = host_ticks_ns();
#ifndef __EMSCRIPTEN__
    if (runner_requested() && !flight_register(game))
        return GAME_ERR;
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
    if ((game->self_test || !game->input.suspended) && !ship_frame(game, elapsed)) {
        fputs("Spaceship simulation failed.\n", stderr);
        return GAME_ERR;
    }
    flight_update_title(game);
    if (!flight_draw(game, width_px, height_px)) {
        fputs("Spaceship frame failed to render.\n", stderr);
        return GAME_ERR;
    }
    if (game->self_test)
        ++game->frames;
    bool done = game->self_test && game->frames == game->test_frames;
    if (done && !flight_check(game, width_px, height_px))
        return GAME_ERR;
    window_swap(game->window);
    return done ? GAME_DONE : GAME_OK;
}

void game_destroy(game_t *game)
{
    if (!game)
        return;
    audio_sound_destroy(game->camera_cue);
    flight_context(game, false);
    window_destroy(game->window);
    free(game->lamps);
    free(game);
}

static bool flight_options(game_t *game, int argc, char **argv)
{
    assert(game);
    if (argc > FLIGHT_MAX_ARGS || (runner_requested() && argc > 1))
        return false;
    game->filtered = FLIGHT_LIGHT.shadow.filtered;
    game->self_test = argc > 1 && strcmp(argv[argc - 1], "--self-test") == 0;
    game->test_frames = FLIGHT_TEST_FRAMES;
    int32_t options = argc - 1 - (int32_t)game->self_test;
    if (options <= 0)
        return true;
    if (options != 1)
        return false;
    return flight_mode(game, argv[1]);
}

static bool flight_mode(game_t *game, const char *mode)
{
    if (strcmp(mode, "--gate-lights") == 0) {
        game->lamps = calloc(FLIGHT_LAMPS, sizeof(*game->lamps));
        return game->lamps != NULL;
    }
    if (strcmp(mode, "--occlusion") == 0) {
        game->occlusion = true;
        return true;
    }
    bool both = strcmp(mode, "--adaptive-temporal") == 0;
    game->temporal = both || strcmp(mode, "--temporal") == 0;
    if (both || strcmp(mode, "--adaptive") == 0)
        return quality_init(&game->resolution, FLIGHT_BUDGET) == QUALITY_OK;
    if (game->temporal)
        return true;
    if (strcmp(mode, "--grayscale") == 0) {
        game->monochrome = true;
        return true;
    }
#ifndef __EMSCRIPTEN__
    if (strcmp(mode, "--preview") == 0) {
        game->preview = true;
        return true;
    }
#endif
#ifdef SPACESHIP_TESTS
    if (game->self_test && scenario_select(&game->scenario, mode)) {
        game->expect_peer = game->scenario == SCENARIO_MULTIPLAYER;
        game->test_frames = game->scenario == SCENARIO_FLIGHT ?
                            SCENARIO_RESET_FRAME + 1 + FLIGHT_TEST_FRAMES : 1;
        return true;
    }
#endif
    return false;
}

#ifndef __EMSCRIPTEN__
static bool flight_register(game_t *game)
{
    assert(game && game->window);
    static const runner_callbacks_t callbacks = {
        .step = flight_replay_step, .draw = flight_draw, .hash = flight_replay_hash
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
    }) == RUNNER_OK;
}

static bool flight_replay_step(game_t *game, float elapsed_s, replay_look_t look)
{
    assert(game);
    if (elapsed_s != SHIP_CLOCK.step_s || look.yaw_rad != 0 || look.pitch_rad != 0 ||
        !flight_controls(game, &game->input, elapsed_s))
        return false;
    flight_update_title(game);
    return true;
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

static bool flight_grayscale(render_post_t *post)
{
    enum { FLIGHT_SHADER_BYTES = 4096 };
    assert(post);
    char path[PATH_BYTES];
    char source[FLIGHT_SHADER_BYTES];
    size_t bytes = 0;
    if (path_join(path, sizeof(path), host_base_path(), "assets/grayscale.frag") != PATH_OK ||
        host_read_file(source, &bytes, sizeof(source) - 1, path) != HOST_OK || !bytes ||
        memchr(source, 0, bytes)) {
        fputs("Spaceship grayscale shader could not be read.\n", stderr);
        return false;
    }
    source[bytes] = 0;
    return render_post_init(post, source) == RENDER_OK;
}

static bool flight_lamps(game_t *game)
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
    vec3_t shift;
    if (scene_resolve_ref(display, &origin, game->lamp_origin) != SCENE_OK ||
        scene_world_position(display, &shift, origin) != SCENE_OK)
        return false;
    for (size_t i = 0; i < SPACESHIP_GATE_COUNT; ++i) {
        vec3_t center = vec_add(game->course.route.records[i].center, shift);
        for (size_t j = 0; j < FLIGHT_LAMPS_PER_GATE; ++j) {
            light_t *light = &game->lamps[i * FLIGHT_LAMPS_PER_GATE + j];
            *light = lamp;
            light->position = vec_add(center, offsets[j]);
        }
    }
    return true;
}

static bool flight_context(void *user, bool restored)
{
    game_t *game = user;
    input_interrupt(&game->input);
    flight_cancel_input(&game->controller);
    if (!restored) {
        if (game->renderer_ready) {
#ifndef __EMSCRIPTEN__
            reload_deinit(&game->edits);
#endif
            render_post_deinit(&game->grayscale);
            spaceship_course_deinit(&game->course);
            render_deinit(&game->renderer);
            game->renderer_ready = false;
        }
        return true;
    }
    windsock_t wind = game->course.wind;
    return flight_graphics(game, &wind);
}

static bool flight_graphics(game_t *game, const windsock_t *saved)
{
    if (render_init(&game->renderer) != RENDER_OK)
        return false;
    game->renderer_ready = true;
    render_pass_t features = {
        .env = FLIGHT_LIGHT,
        .local_lights = {.count = game->lamps ? FLIGHT_LAMPS : 0},
        .temporal = game->temporal
    };
    if (render_prepare(&game->renderer, &features) != RENDER_OK)
        return false;
    if (game->self_test &&
        render_post_is_live(&game->renderer.temporal.resolve) != game->temporal)
        return false;
#ifndef __EMSCRIPTEN__
    if (game->preview && !flight_reload(game) && game->self_test)
        return false;
#endif
    return (!game->monochrome || flight_grayscale(&game->grayscale)) &&
           spaceship_course_init(&game->course) &&
           (!game->occlusion || flight_occluder(game)) && flight_scene(game, saved);
}

static bool flight_occluder(game_t *game)
{
    assert(game);
    mesh_cpu_t hull = {0};
    if (!spaceship_course_body(&hull))
        return false;
    game->face.vao = game->course.hull.vao;
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; ++i) {
        mesh_vertex_t v = hull.vertices[hull.indices[i]];
        game->face.triangle[i] = vec_make(v.px, v.py, v.pz);
    }
    mesh_cpu_deinit(&hull);
    return true;
}

#ifndef __EMSCRIPTEN__
static bool flight_reload(game_t *game)
{
    assert(game && game->preview);
    char material[PATH_BYTES], obj[PATH_BYTES], fragment[PATH_BYTES];
    const char *base = host_base_path();
    if (path_join(material, sizeof(material), base, "assets/hull.material") != PATH_OK ||
        path_join(obj, sizeof(obj), base, "assets/meshes/hull.obj") != PATH_OK ||
        path_join(fragment, sizeof(fragment), base, "assets/preview.frag") != PATH_OK)
        return false;
    reload_paths_t paths = {.material = material, .obj = obj, .fragment = fragment};
    reload_status_t status = reload_files(&game->edits, paths);
    if (status == RELOAD_OK) {
        ++game->preview_revision;
        puts("Loaded hull, material and post effect.");
        return true;
    }
    fprintf(stderr, "Preview unchanged. Reload status %d. Retry with F5.\n", status);
    return false;
}

static bool flight_preview(game_t *game, render_pass_t *pass)
{
    scene_t *display = &game->view.display;
    if (render_post_is_live(&game->edits.post)) {
        size_t ship = game->course.ship;
        if (scene_set_drawable(display, ship, game->edits.mesh, game->course.white) !=
            SCENE_OK || scene_set_material(display, ship, game->edits.material) != SCENE_OK)
            return false;
        pass->env.shadow.cache_revision += game->preview_revision;
        pass->post = &game->edits.post;
        pass->time_s = game->preview_s;
    }
    return true;
}
#endif

static bool flight_setup(game_t *game)
{
    assert(game);
    spaceship_pilot_reset(&game->pilot);
    return input_init(&game->input, SHIP_MAP) == INPUT_OK &&
           flight_init(&game->controller, &SHIP_FLIGHT) == FLIGHT_OK &&
           timestep_init(&game->clock, SHIP_CLOCK) == TIMESTEP_OK &&
           flight_graphics(game, NULL);
}

static bool flight_scene(game_t *game, const windsock_t *saved)
{
    assert(game);
    if (!spaceship_view_init(&game->view) ||
        !spaceship_course_place(&game->course, &game->view.scene))
        return false;
    if (saved)
        game->course.wind = *saved;
    scene_t *scene = &game->view.scene;
    size_t origin = NN_NONE;
    return (!game->lamps || (scene_add(scene, &origin, NN_NONE) == SCENE_OK &&
                             scene_capture_ref(scene, &game->lamp_origin, origin) == SCENE_OK)) &&
           (!game->occlusion ||
            scene_capture_ref(scene, &game->face.node, game->course.ship) == SCENE_OK) &&
           spaceship_view_snap(&game->view, &game->course, &game->pilot);
}

static bool ship_frame(game_t *game, float elapsed)
{
    assert(game);
    input_t scripted = {.map = SHIP_MAP};
    const input_t *input = &game->input;
    if (game->self_test) {
#ifdef SPACESHIP_TESTS
        if (game->frames == 0 &&
            !scenario_simulate(game->scenario, &game->pilot, &game->course, &game->view.scene))
            return false;
        if (game->scenario == SCENARIO_MULTIPLAYER || game->scenario == SCENARIO_REWIND) {
            windsock_t *wind = &game->course.wind;
            return spaceship_wind(wind, &game->pilot.state, SHIP_CLOCK.step_s) &&
                   spaceship_view_snap(&game->view, &game->course, &game->pilot);
        }
        scenario_input(game->scenario, game->frames, &scripted);
#ifndef __EMSCRIPTEN__
        if (game->preview && game->frames == 1)
            input_feed_key(&scripted, INPUT_KEY_F5, true);
#endif
#endif
        input_feed_key(&scripted, INPUT_KEY_W, true);
        elapsed = 1.0f / (float)FLIGHT_TEST_HZ;
        input = &scripted;
    }
    return flight_controls(game, input, elapsed);
}

static bool flight_controls(game_t *game, const input_t *input, float elapsed)
{
    assert(game && input);
#ifndef __EMSCRIPTEN__
    if (game->preview) {
        game->preview_s += elapsed;
        if (input_is_pressed(input, SHIP_RELOAD) && !flight_reload(game) && game->self_test)
            return false;
    }
#endif
    bool wide = game->pilot.wide;
    if (input_is_pressed(input, SHIP_FILTER))
        game->filtered = !game->filtered;
    if (input_is_pressed(input, SHIP_RESET)) {
        game->reset_history = true;
        flight_reset(&game->controller);
        spaceship_pilot_reset(&game->pilot);
        return timestep_init(&game->clock, SHIP_CLOCK) == TIMESTEP_OK &&
               flight_scene(game, NULL);
    }
    if (input_is_pressed(input, SHIP_CAMERA)) {
        game->reset_history = true;
        game->pilot.wide = !wide;
    }
    windsock_t *wind = &game->course.wind;
    if (input_is_pressed(input, SHIP_GUST))
        windsock_gust(wind);
    if (!flight_advance(game, input, elapsed))
        return false;
    if (wide != game->pilot.wide && !game->self_test && game->camera_cue &&
        audio_sound_play(game->camera_cue) != AUDIO_OK) {
        fputs("Spaceship camera audio disabled after playback failure.\n", stderr);
        audio_sound_destroy(game->camera_cue);
        game->camera_cue = NULL;
    }
    return true;
}

static bool flight_advance(game_t *game, const input_t *input, float elapsed)
{
    size_t steps = 0;
    if (!spaceship_latch(&game->controller, input, elapsed) ||
        timestep_advance(&game->clock, &steps, elapsed) != TIMESTEP_OK)
        return false;
    for (size_t i = 0; i < steps; ++i) {
        if (!spaceship_view_step(&game->view, &game->course, &game->pilot, &game->controller))
            return false;
    }
    return true;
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

static bool flight_draw(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game);
    spaceship_view_t *view = &game->view;
    spaceship_frame_t frame = {&game->controller, timestep_alpha(&game->clock)};
    if (!spaceship_view_present(view, &game->course, &game->pilot, frame))
        return false;
    if (game->lamps && !flight_lamps(game))
        return false;
    render_pass_t pass = {
        .scene = &view->display, .camera = &view->camera, .env = FLIGHT_LIGHT,
        .local_lights = {.lights = game->lamps, .count = game->lamps ? FLIGHT_LAMPS : 0},
        .post = game->monochrome ? &game->grayscale : NULL,
        .occluder = game->occlusion ? &game->face : NULL,
        .width_px = width_px, .height_px = height_px
    };
#ifndef __EMSCRIPTEN__
    if (!flight_preview(game, &pass))
        return false;
    pass.measure_gpu = runner_requested();
#endif
    if (scene_world_position(pass.scene, &pass.env.shadow.center, game->course.ship) != SCENE_OK)
        return false;
    pass.env.shadow.filtered = game->filtered;
    hud_view_t hud = {width_px, height_px, window_display_scale(game->window)};
    if (!flight_render(game, &pass) || !flight_hud(game, hud))
        return false;
#ifdef SPACESHIP_TESTS
    if (game->scenario == SCENARIO_FLIGHT &&
        !scenario_check(game->frames, &game->pilot, &game->course, &pass)) {
        fprintf(stderr, "Spaceship manoeuvre failed on frame %zu.\n", game->frames);
        return false;
    }
#endif
    return true;
}

static bool flight_render(game_t *game, render_pass_t *pass)
{
    assert(game && pass);
    quality_t *policy = &game->resolution;
    pass->temporal = game->temporal;
    pass->reset_history = game->reset_history;
    game->reset_history = false;
    if (!policy->budget_ns)
        return render_draw(&game->renderer, pass) == RENDER_OK;
    const render_target_t *target = &game->renderer.scene_target;
    uint8_t scale = FLIGHT_SCALE[policy->level];
    bool changed = quality_scene_pixels(pass->width_px, scale) != target->width_px ||
                   quality_scene_pixels(pass->height_px, scale) != target->height_px;
    if (pass->reset_history || changed) {
        quality_interrupt(policy);
        game->previous_draw_ns = 0;
    }
    pass->scene_percent = scale;
    pass->measure_gpu = true;
    uint64_t start = host_ticks_ns();
    if (render_draw(&game->renderer, pass) != RENDER_OK)
        return false;
    const perf_render_t *stats = &game->renderer.stats;
    if (game->previous_draw_ns) {
        quality_frame_t frame = {
            .cadence_ns = start - game->previous_draw_ns, .cpu_ns = host_ticks_ns() - start,
            .gpu_ns = stats->gpu_ns, .gpu_fresh = stats->gpu_fresh,
            .gpu_supported = stats->gpu_supported
        };
        quality_sample_frame(policy, frame);
    }
    game->previous_draw_ns = start;
    return true;
}

static bool flight_hud(game_t *game, hud_view_t view)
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
        return false;
    if (game->resolution.budget_ns || game->temporal) {
        size_t room = sizeof(line) - (size_t)bytes;
        const render_target_t *scene = &game->renderer.scene_target;
        int extra = snprintf(line + bytes, room, "  %s%s%" PRId32 "X%" PRId32,
                             game->resolution.budget_ns ? "AUTO " : "",
                             game->temporal ? "TAA " : "", scene->width_px, scene->height_px);
        if (extra <= 0 || (size_t)extra >= room)
            return false;
    }
    return render_draw_hud_text(&game->renderer, view, line, style) == RENDER_OK;
}

static bool flight_check(game_t *game, int32_t width_px, int32_t height_px)
{
    assert(game && width_px > 0 && height_px > 0);
    if ((size_t)width_px > SIZE_MAX / FLIGHT_RGBA / (size_t)height_px)
        return false;
    size_t bytes = (size_t)width_px * (size_t)height_px * FLIGHT_RGBA;
    uint8_t *pixels = malloc(bytes);
    hud_view_t view = {width_px, height_px, window_display_scale(game->window)};
    bool drawn = pixels && window_display_scale(NULL) == 1 && view.scale > 0 &&
                 render_read_rgba(pixels, width_px, height_px) == RENDER_OK &&
                 flight_picture(game, pixels, view);
    free(pixels);
    bool device_ok = render_device_is_ok();
    uint64_t draws = game->renderer.stats.draw_calls;
    if (!drawn || !device_ok || draws == 0 ||
        game->pilot.state.motion.speed_mps <= FLIGHT_TEST_MIN_SPEED_MPS ||
        game->pilot.state.motion.position.z >= -FLIGHT_TEST_MIN_TRAVEL_M) {
        fprintf(stderr, "Spaceship self-test failed. "
                "Hull %d, GL %d, draws %" PRIu64 ", speed %.2f, z %.2f.\n",
                (int)drawn, (int)device_ok, draws, (double)game->pilot.state.motion.speed_mps,
                (double)game->pilot.state.motion.position.z);
        return false;
    }
    if (game->lamps) {
        const light_clusters_t *clusters = &game->renderer.light_clusters;
        uint64_t total = clusters->queries * FLIGHT_LAMPS;
        if (!clusters->candidates || clusters->candidates >= total)
            return false;
        printf("Gate lighting tested %" PRIu64 " of %" PRIu64 " candidates.\n",
               clusters->candidates, total);
    }
    puts("Spaceship self-test passed.");
    return true;
}

static bool flight_picture(const game_t *game, const uint8_t *pixels, hud_view_t view)
{
    assert(game && pixels);
    size_t width = (size_t)view.width_px;
    if (game->monochrome && !flight_is_gray(pixels, width * (size_t)view.height_px))
        return false;
    flight_pixels_t counts = {.monochrome = game->monochrome};
    for (int32_t y = 0; y < view.height_px; ++y) {
        const uint8_t *row = pixels + (size_t)y * width * FLIGHT_RGBA;
        flight_measure_row(&counts, row, view, y);
    }
    if (counts.hull >= FLIGHT_MIN_HULL_PIXELS && counts.sky >= width &&
        counts.hud >= FLIGHT_MIN_HUD_PIXELS &&
        (!game->expect_peer || counts.peer >= FLIGHT_MIN_HULL_PIXELS))
        return true;
    fprintf(stderr, "Spaceship pixels. Hull %zu, peer %zu, sky %zu, HUD %zu.\n",
            counts.hull, counts.peer, counts.sky, counts.hud);
    return false;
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
        if (top && blue < FLIGHT_HULL_BLUE_MIN)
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
