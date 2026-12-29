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
    .shadow = {.radius_m = 40, .bias = 0.001f, .strength = 0.6f, .filtered = true},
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
    render_post_t grayscale;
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

/* Load and compile the optional grayscale effect from the game assets. */
static bool flight_grayscale(render_post_t *post);

/* Set up the scene, the chase eye and the input map. */
static bool flight_setup(game_t *game);

/* Rebuild the flight graph from the same uploaded meshes at launch or on reset. */
static bool flight_scene(game_t *game);

/* Read the input map and step the shared pilot, or drive fixed smoke input. */
static bool ship_frame(game_t *game, float elapsed);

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
        fputs("Run spaceship [--grayscale|--adaptive|--temporal|--adaptive-temporal] "
              "[--self-test].\n", stderr);
        return GAME_ERR;
    }
    window_cfg_t window = {"2NN3D Spaceship", FLIGHT_WIDTH_PX, FLIGHT_HEIGHT_PX, false};
    if (window_create(&game->window, window) != WINDOW_OK) {
        fprintf(stderr, "Spaceship window failed. %s\n", window_last_error());
        return GAME_ERR;
    }
    if (render_init(&game->renderer) != RENDER_OK) {
        fputs("Spaceship renderer failed to initialize.\n", stderr);
        return GAME_ERR;
    }
    game->renderer_ready = true;
    if (game->monochrome && !flight_grayscale(&game->grayscale))
        return GAME_ERR;
    if (!flight_setup(game)) {
        fputs("Spaceship course failed to initialize.\n", stderr);
        return GAME_ERR;
    }
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), host_base_path(), "assets/switch.wav") != PATH_OK ||
        audio_sound_create(&game->camera_cue, path) != AUDIO_OK)
        fputs("Spaceship camera audio unavailable.\n", stderr);
    game->last_ns = host_ticks_ns();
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
    if (width_px <= 0 || height_px <= 0 || elapsed > FLIGHT_CUT_S)
        game->reset_history = true;
    if (width_px <= 0 || height_px <= 0)
        return GAME_OK;
    if (!ship_frame(game, elapsed)) {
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
    if (game->renderer_ready) {
        render_post_deinit(&game->grayscale);
        spaceship_course_deinit(&game->course);
        render_deinit(&game->renderer);
    }
    window_destroy(game->window);
    free(game);
}

static bool flight_options(game_t *game, int argc, char **argv)
{
    assert(game);
    if (argc > FLIGHT_MAX_ARGS)
        return false;
    game->filtered = FLIGHT_LIGHT.shadow.filtered;
    game->self_test = argc > 1 && strcmp(argv[argc - 1], "--self-test") == 0;
    game->test_frames = FLIGHT_TEST_FRAMES;
    int32_t options = argc - 1 - (int32_t)game->self_test;
    if (options <= 0)
        return true;
    if (options != 1)
        return false;
    bool both = strcmp(argv[1], "--adaptive-temporal") == 0;
    game->temporal = both || strcmp(argv[1], "--temporal") == 0;
    if (both || strcmp(argv[1], "--adaptive") == 0)
        return quality_init(&game->resolution, FLIGHT_BUDGET) == QUALITY_OK;
    if (game->temporal)
        return true;
    if (strcmp(argv[1], "--grayscale") == 0) {
        game->monochrome = true;
        return true;
    }
#ifdef SPACESHIP_TESTS
    if (game->self_test && scenario_select(&game->scenario, argv[1])) {
        game->expect_peer = game->scenario == SCENARIO_MULTIPLAYER;
        game->test_frames = game->scenario == SCENARIO_FLIGHT ?
                            SCENARIO_RESET_FRAME + 1 + FLIGHT_TEST_FRAMES : 1;
        return true;
    }
#endif
    return false;
}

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

static bool flight_setup(game_t *game)
{
    assert(game);
    spaceship_pilot_reset(&game->pilot);
    return input_init(&game->input, SHIP_MAP) == INPUT_OK &&
           flight_init(&game->controller, &SHIP_FLIGHT) == FLIGHT_OK &&
           timestep_init(&game->clock, SHIP_CLOCK) == TIMESTEP_OK &&
           spaceship_course_init(&game->course) && flight_scene(game);
}

static bool flight_scene(game_t *game)
{
    assert(game);
    return spaceship_view_init(&game->view) &&
           spaceship_course_place(&game->course, &game->view.scene) &&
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
    bool wide = game->pilot.wide;
    if (input_is_pressed(input, SHIP_FILTER))
        game->filtered = !game->filtered;
    if (input_is_pressed(input, SHIP_RESET)) {
        game->reset_history = true;
        flight_reset(&game->controller);
        spaceship_pilot_reset(&game->pilot);
        return timestep_init(&game->clock, SHIP_CLOCK) == TIMESTEP_OK && flight_scene(game);
    }
    if (input_is_pressed(input, SHIP_CAMERA)) {
        game->reset_history = true;
        game->pilot.wide = !wide;
    }
    windsock_t *wind = &game->course.wind;
    if (input_is_pressed(input, SHIP_GUST))
        windsock_gust(wind);
    size_t steps = 0;
    if (!spaceship_latch(&game->controller, input, elapsed) ||
        timestep_advance(&game->clock, &steps, elapsed) != TIMESTEP_OK)
        return false;
    for (size_t i = 0; i < steps; ++i) {
        if (!spaceship_view_step(&game->view, &game->course, &game->pilot, &game->controller))
            return false;
    }
    if (wide != game->pilot.wide && !game->self_test && game->camera_cue &&
        audio_sound_play(game->camera_cue) != AUDIO_OK) {
        fputs("Spaceship camera audio disabled after playback failure.\n", stderr);
        audio_sound_destroy(game->camera_cue);
        game->camera_cue = NULL;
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
    if (!spaceship_view_present(view, &game->course, &game->pilot, &game->clock))
        return false;
    render_pass_t pass = {
        .scene = &view->display, .camera = &view->camera, .env = FLIGHT_LIGHT,
        .post = game->monochrome ? &game->grayscale : NULL,
        .width_px = width_px, .height_px = height_px
    };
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
