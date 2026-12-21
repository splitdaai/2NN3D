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
#include "nn3d/window.h"

#include "course.h"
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
    FLIGHT_HULL_COLOR_DELTA = 30,
    FLIGHT_PAD_TURN = 0,
    FLIGHT_PAD_TILT,
    FLIGHT_PAD_THRUST,
    FLIGHT_PAD_BRAKE
};

static const double FLIGHT_NS_TO_S = 1e-9;
static const float FLIGHT_TEST_MIN_SPEED_MPS = 10;
static const float FLIGHT_TEST_MIN_TRAVEL_M = 2;
static const float FLIGHT_TRIGGER_PRESS = 0.5f;

static const input_axis_bind_t FLIGHT_AXES[] = {
    {.action = FLIGHT_PAD_TURN, .source = INPUT_SOURCE_PAD_LEFT_X},
    {.action = FLIGHT_PAD_TILT, .source = INPUT_SOURCE_PAD_LEFT_Y},
    {.action = FLIGHT_PAD_THRUST, .source = INPUT_SOURCE_PAD_RIGHT_Y},
    {.action = FLIGHT_PAD_BRAKE, .source = INPUT_SOURCE_PAD_LEFT_TRIGGER}
};

static const camera_flight_cfg_t FLIGHT_CAMERA = {
    .close_arm = {.distance_m = 8.8f, .height_m = 2.45f},
    .wide_arm = {.distance_m = 13, .height_m = 3.8f},
    .speed_s = 0.02f, .lead_m = 4, .look_height_m = 0.8f, .floor_m = 2
};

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
    scene_t scene;
    camera_t camera;
    window_t *window;
    size_t camera_node;
    input_t input;
    spaceship_pilot_t pilot;
    spaceship_course_t course;
    audio_sound_t *camera_cue;
    render_post_t grayscale;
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
static bool flight_step(game_t *game, float elapsed);

/* Drive the same pilot, airflow, shadow and camera controls during play and scripted flight. */
static bool flight_controls(game_t *game, const input_t *input, float elapsed);

/* Expose current speed and course progress in the native and browser title. */
static void flight_update_title(game_t *game);

/* Drive scene transforms from the current pilot and render the playable view. */
static bool flight_draw(game_t *game, int32_t width_px, int32_t height_px);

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
        fputs("Run spaceship with optional --grayscale and/or --self-test.\n", stderr);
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
    if (game->input.quit || game->input.pressed[INPUT_KEY_ESCAPE])
        return game->self_test ? GAME_ERR : GAME_DONE;
    int32_t width_px = 0;
    int32_t height_px = 0;
    window_drawable_size(game->window, &width_px, &height_px);
    uint64_t now = host_ticks_ns();
    float elapsed = (float)((double)(now - game->last_ns) * FLIGHT_NS_TO_S);
    game->last_ns = now;
    if (width_px <= 0 || height_px <= 0)
        return GAME_OK;
    if (!flight_step(game, elapsed)) {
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
    static const input_map_t map = {
        .axes = FLIGHT_AXES, .axis_count = sizeof(FLIGHT_AXES) / sizeof(FLIGHT_AXES[0]),
        .left_stick = {.inner = 0.12f}, .right_stick = {.inner = 0.12f}
    };
    assert(game);
    spaceship_pilot_reset(&game->pilot);
    return input_init(&game->input, map) == INPUT_OK &&
           spaceship_course_init(&game->course) && flight_scene(game);
}

static bool flight_scene(game_t *game)
{
    static const camera_cfg_t camera = {
        .lens = {0.91f, 0.18f, 6500},
        .chase = {.min_length_m = 0.2f, .terrain_samples = 1}
    };
    assert(game);
    return scene_init(&game->scene) == SCENE_OK &&
           scene_add(&game->scene, &game->camera_node, NN_NONE) == SCENE_OK &&
           camera_init(&game->camera, camera) == CAMERA_OK &&
           scene_capture_ref(&game->scene, &game->camera.node, game->camera_node) == SCENE_OK &&
           spaceship_course_place(&game->course, &game->scene);
}

static bool flight_step(game_t *game, float elapsed)
{
    assert(game);
    input_t scripted = {0};
    const input_t *input = &game->input;
    if (game->self_test) {
#ifdef SPACESHIP_TESTS
        if (game->frames == 0 &&
            !scenario_simulate(game->scenario, &game->pilot, &game->course, &game->scene))
            return false;
        if (game->scenario == SCENARIO_MULTIPLAYER || game->scenario == SCENARIO_REWIND) {
            windsock_t *wind = &game->course.wind;
            *wind = windsock_flight(*wind, &game->pilot, game->pilot.elapsed_s);
            return true;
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
    spaceship_axes_t axes = {
        .turn = input_axis(input, FLIGHT_PAD_TURN),
        .tilt = -input_axis(input, FLIGHT_PAD_TILT),
        .thrust = -input_axis(input, FLIGHT_PAD_THRUST),
        .brake = input_axis(input, FLIGHT_PAD_BRAKE) > FLIGHT_TRIGGER_PRESS
    };
    spaceship_controls_t controls = {.input = input, .axes = axes};
    if (!spaceship_pilot_step(&game->pilot, controls, game->course.route.gates, elapsed))
        return false;
    if (input->pressed[INPUT_KEY_F3])
        game->filtered = !game->filtered;
    if (input->pressed[INPUT_KEY_R] || input->pressed[INPUT_PAD_EAST])
        return flight_scene(game);
    windsock_t *wind = &game->course.wind;
    if (input->pressed[INPUT_KEY_F2])
        *wind = windsock_gust(*wind);
    *wind = windsock_flight(*wind, &game->pilot, elapsed);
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
    int32_t speed = (int32_t)game->pilot.speed_mps;
    size_t gate = game->pilot.gate;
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
    scene_t *scene = &game->scene;
    const spaceship_pilot_t *pilot = &game->pilot;
    vec3_t attitude = vec_make(pilot->pitch_rad, -pilot->yaw_rad, pilot->roll_rad);
    camera_flight_t target = {
        .position_m = pilot->position, .euler_rad = attitude, .speed_mps = pilot->speed_mps,
        .toggle = pilot->wide != game->camera.flight_wide
    };
    if (!spaceship_course_wind(&game->course, scene) ||
        scene_set_position_immediate(scene, game->course.ship, pilot->position) != SCENE_OK ||
        scene_set_euler_immediate(scene, game->course.ship, attitude) != SCENE_OK ||
        camera_step_flight(&game->camera, scene, FLIGHT_CAMERA, target) != CAMERA_OK)
        return false;
    scene_update(scene);
    render_pass_t pass = {
        .scene = scene, .camera = &game->camera, .env = FLIGHT_LIGHT,
        .post = game->monochrome ? &game->grayscale : NULL,
        .width_px = width_px, .height_px = height_px
    };
    pass.env.shadow.center = pilot->position;
    pass.env.shadow.filtered = game->filtered;
    hud_view_t view = {width_px, height_px, window_display_scale(game->window)};
    if (render_draw(&game->renderer, &pass) != RENDER_OK || !flight_hud(game, view))
        return false;
#ifdef SPACESHIP_TESTS
    if (game->scenario == SCENARIO_FLIGHT &&
        !scenario_check(game->frames, pilot, &game->course, &pass)) {
        fprintf(stderr, "Spaceship manoeuvre failed on frame %zu.\n", game->frames);
        return false;
    }
#endif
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
                         (int32_t)game->pilot.speed_mps, game->pilot.gate, SPACESHIP_GATE_COUNT,
                         gust ? gust : filter);
    return bytes > 0 && (size_t)bytes < sizeof(line) &&
           render_draw_hud_text(&game->renderer, view, line, style) == RENDER_OK;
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
        game->pilot.speed_mps <= FLIGHT_TEST_MIN_SPEED_MPS ||
        game->pilot.position.z >= -FLIGHT_TEST_MIN_TRAVEL_M) {
        fprintf(stderr, "Spaceship self-test failed. "
                "Hull %d, GL %d, draws %" PRIu64 ", speed %.2f, z %.2f.\n",
                (int)drawn, (int)device_ok, draws, (double)game->pilot.speed_mps,
                (double)game->pilot.position.z);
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
