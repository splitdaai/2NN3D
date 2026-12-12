/* rover.c: owns the window, the engine objects, and the fixed-step frame. */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "nn3d/host.h"
#include "nn3d/hud.h"
#include "nn3d/path.h"
#include "nn3d/settings.h"
#include "rover.h"

enum {
    ROVER_WINDOW_W = 1280,
    ROVER_WINDOW_H = 720,
    ROVER_SIM_HZ = 60,
    ROVER_MAX_STEPS = 5,
    ROVER_HOLD_STEPS = 4,
    ROVER_PROBE_BYTES = 64,
    ROVER_PROBE_X_PX = 24,
    ROVER_PROBE_Y_PX = 55,
    ROVER_PROBE_LINE_PX = 16,
    ROVER_PROBE_SCALE = 2,
    ROVER_TITLE_BYTES = 128,
    ROVER_SETTINGS_BYTES = 4096
};

static const float ROVER_STEP_S = 1.0f / (float)ROVER_SIM_HZ;
static const float ROVER_FRAME_MAX_S = 0.25f;
static const float ROVER_NS_PER_S = 1000000000.0f;
static const float ROVER_NOTICE_WIDTH = 232.0f;
static const vec3_t ROVER_HUD_BACKGROUND = {.x = 0.06f, .y = 0.12f, .z = 0.16f};
static const vec3_t ROVER_GATE_OFFSET = {.z = -3};
static const vec3_t ROVER_GATE_HALF = {.x = 1.5f, .y = 1, .z = 0.5f};
static const float ROVER_NEAR_M = 3;
static const float ROVER_LOOK_M = 8;
static const float ROVER_IMPACT_MPS = 2.0f;
static const float ROVER_IMPACT_NOTICE_S = 0.6f;
static const char ROVER_ASSET_DIR[] = "assets";
static const char ROVER_CHASE[] = "chase";
static const char ROVER_FREE[] = "free";

static const char ROVER_GRAYSCALE[] =
    "in vec2 v_uv;\n"
    "uniform sampler2D u_scene;\n"
    "out vec4 f_color;\n"
    "void main() {\n"
    "    vec4 scene = texture(u_scene, v_uv);\n"
    "    float luminance = dot(scene.rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "    f_color = vec4(vec3(luminance), scene.a);\n"
    "}\n";

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define ROVER_TRY(expr)                       \
    do {                                      \
        rover_status_t rover_try_s_ = (expr); \
        if (rover_try_s_ != ROVER_OK)         \
            return rover_try_s_;              \
    } while (0)

typedef struct {
    physics_segment_hit_t hit;
    size_t nearby;
    const char *crossing;
} rover_probe_t;

typedef struct {
    char gate[ROVER_PROBE_BYTES];
    char ahead[ROVER_PROBE_BYTES];
} rover_readout_t;

/* Return the fallback label when no temporary notice or physics readout has priority. */
static const char *rover_camera_label(const rover_t *rover);

/* Labels the shadow selection, gust or camera mode. Returns ROVER_ERR_DRAW on failure. */
static rover_status_t rover_draw_hud(rover_t *rover, hud_view_t view);

/* Draw the live physics readout under the main HUD. */
static rover_status_t rover_draw_probes(rover_t *rover, hud_view_t view);

/* Query the rover's surroundings at the current simulation pose. */
static rover_status_t rover_read_probe(const rover_t *rover, rover_probe_t *out);

/* Format two HUD lines. Return ROVER_ERR_DRAW on formatting failure or truncation. */
static rover_status_t rover_format_probe(rover_readout_t *out, const rover_probe_t *probe);

/* True when snprintf wrote a complete line, including the terminator. */
static bool rover_is_complete_line(int length, size_t capacity);

/* Opens the GL window. Fails with ROVER_ERR_WINDOW. */
static rover_status_t rover_open_window(rover_t *rover, bool grab_mouse);

/* Starts the engine objects and the demo. Fails with ROVER_ERR_BOOT. */
static rover_status_t rover_boot(rover_t *rover, bool interactive);

/* Restore the camera preference, preserving unreadable or newer files on disk. */
static rover_status_t rover_load_settings(rover_t *rover);

/* Store the current camera mode after a change in interactive play. */
static rover_status_t rover_save_settings(const rover_t *rover);

/* Seed a writable camera field with the current mode. Borrows sizeof(ROVER_CHASE) bytes. */
static settings_field_t rover_camera_field(char *mode, bool chase);

/* Only the two playable camera modes can be round-tripped. */
static bool rover_is_camera_mode(const char *mode);

/* Disable further file access after a failed read or write. Play can continue. */
static void rover_disable_settings(rover_t *rover);

/* Initializes input, scene, physics, timestep, and the renderer. */
static rover_status_t rover_boot_engine(rover_t *rover);

/* Loads the demo from the assets directory beside the program. The path
 * is kept in the rover because the demo borrows it. */
static rover_status_t rover_boot_demo(rover_t *rover);

/* Prints what failed and its status code, then returns status. */
static rover_status_t rover_report(rover_status_t status, const char *what, int code);

/* Seconds since the previous frame. Updates the clock sample. */
static float rover_elapsed_s(rover_t *rover);

/* Runs the frame's input pass, the fixed steps that are due, and the
 * camera pass. Fails with ROVER_ERR_STEP. */
static rover_status_t rover_simulate(rover_t *rover, float frame_s);

/* Age the notice even during a hold. F4 adds or removes the preview gate.
 * Reset replaces an enabled gate so its previous overlaps cannot survive. */
static rover_status_t rover_update_impacts(rover_t *rover, float frame_s);

/* Add the preview root and capture the player and gate lifetimes. Undo a failed setup. */
static rover_status_t rover_add_gate(rover_t *rover);

/* Position the new root and attach its trigger. Roll back the body on capture failure. */
static rover_status_t rover_attach_gate(rover_t *rover, size_t node);

/* Resolve both owners before releasing either. A replacement must survive a stale gate. */
static rover_status_t rover_remove_gate(rover_t *rover);

/* Visit the entire report even if a hard impact precedes a gate transition. */
static const char *rover_read_contacts(rover_t *rover);

/* Keep the last transition of this gate and player. Ignore props and reused slots. */
static void rover_track_crossing(rover_t *rover, const physics_event_t *event);

/* Return a display label for a hard player contact, or NULL for all other events. */
static const char *rover_impact_label(const physics_event_t *event, nn_ref_t player);

/* Equal slots name the same allocation only while both generations match. */
static bool rover_is_same_ref(nn_ref_t left, nn_ref_t right);

/* Pin the impact pose and consume any steps already paid for by this frame. */
static rover_status_t rover_hold_impact(rover_t *rover, const char *label, size_t pending);

/* Maps a demo failure onto ROVER_ERR_STEP. */
static rover_status_t rover_from_demo(demo_status_t status);

/* Rewrites the window title when chase or collider state changed. */
static void rover_retitle(rover_t *rover);

rover_status_t rover_init(rover_t *rover, bool interactive)
{
    if (rover == NULL)
        return ROVER_ERR_ARG;
    memset(rover, 0, sizeof(*rover));
    rover->gate_node = NN_REF_NONE;
    rover->gate_body = NN_REF_NONE;
    rover->gate_player = NN_REF_NONE;

    rover_status_t status = rover_open_window(rover, interactive);
    if (status == ROVER_OK)
        status = rover_boot(rover, interactive);
    if (status != ROVER_OK)
        rover_deinit(rover);
    return status;
}

rover_status_t rover_enable_grayscale(rover_t *rover)
{
    if (rover == NULL || !rover->renderer_ready)
        return ROVER_ERR_ARG;
    if (render_post_is_live(&rover->grayscale))
        return ROVER_OK;
    render_status_t status = render_post_init(&rover->grayscale, ROVER_GRAYSCALE);
    if (status != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "grayscale shader", (int)status);
    return ROVER_OK;
}

void rover_deinit(rover_t *rover)
{
    if (rover == NULL || rover->window == NULL)
        return;
    render_post_deinit(&rover->grayscale);
    demo_deinit(&rover->demo);
    if (rover->renderer_ready)
        render_deinit(&rover->renderer);
    window_destroy(rover->window);
    rover->window = NULL;
    rover->renderer_ready = false;
}

rover_status_t rover_frame(rover_t *rover, bool *out_quit)
{
    if (rover == NULL || out_quit == NULL)
        return ROVER_ERR_ARG;

    const input_t *in = &rover->input;
    *out_quit = input_has_quit(in) || input_is_pressed(in, DEMO_ACTION_QUIT);
    if (*out_quit)
        return ROVER_OK;
    bool chase = demo_is_chasing(&rover->demo);
    ROVER_TRY(rover_simulate(rover, rover_elapsed_s(rover)));
    if (rover->settings_path[0] && chase != demo_is_chasing(&rover->demo)) {
        if (rover_save_settings(rover) != ROVER_OK)
            rover_disable_settings(rover);
    }
    ROVER_TRY(rover_draw(rover, demo_shows_colliders(&rover->demo)));
    window_swap(rover->window);
    rover_retitle(rover);
    return ROVER_OK;
}

rover_status_t rover_tick(rover_t *rover)
{
    if (rover == NULL)
        return ROVER_ERR_ARG;
    ROVER_TRY(rover_from_demo(demo_begin_frame(&rover->demo)));
    rover->render_alpha = 1;
    ROVER_TRY(rover_from_demo(demo_substep(&rover->demo, ROVER_STEP_S)));
    return rover_from_demo(demo_finish_frame(&rover->demo, ROVER_STEP_S));
}

rover_status_t rover_draw(rover_t *rover, bool colliders)
{
    if (rover == NULL)
        return ROVER_ERR_ARG;

    if (scene_interpolate(&rover->scene, &rover->presentation, rover->render_alpha) != SCENE_OK)
        return ROVER_ERR_DRAW;
    camera_obstacles_t obstacles = { .world = &rover->physics, .terrain = &rover->demo.terrain };
    camera_status_t camera = camera_clamp_chase(&rover->camera, &rover->presentation, obstacles);
    if (camera != CAMERA_OK)
        return rover_report(ROVER_ERR_DRAW, "camera clearance", (int)camera);
    render_pass_t pass = {
        .scene = &rover->presentation,
        .camera = &rover->camera,
        .sky = &rover->demo.sky,
        .physics = &rover->physics,
        .env = demo_env(&rover->demo),
        .post = render_post_is_live(&rover->grayscale) ? &rover->grayscale : NULL,
        .draw_colliders = colliders
    };
    window_drawable_size(rover->window, &pass.width_px, &pass.height_px);

    render_status_t drawn = render_draw(&rover->renderer, &pass);
    if (drawn != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "draw", (int)drawn);
    hud_view_t view = { .width_px = pass.width_px, .height_px = pass.height_px,
                        .scale = window_display_scale(rover->window) };
    return rover_draw_hud(rover, view);
}

static const char *rover_camera_label(const rover_t *rover)
{
    assert(rover);
    if (!demo_is_chasing(&rover->demo))
        return "CAMERA - FREE";
    return rover->camera.cfg.motion.motion_scale > 0 ? "CHASE - MOTION" : "CAMERA - CHASE";
}

static rover_status_t rover_draw_hud(rover_t *rover, hud_view_t view)
{
    static const hud_rect_t background = { .x = 16, .y = 16, .width = 180, .height = 30 };
    hud_rect_t panel = background;
    static const hud_text_style_t label = { .x = 24, .y = 23, .pixel_size = 3, .color = {1, 1, 1} };
    const char *mode = windsock_label(&rover->demo.windsock);
    if (rover->demo.shadow_notice_s > 0) {
        mode = rover->demo.filtered_shadows ? "SHADOWS - FILTERED" : "SHADOWS - NEAREST";
        panel.width = ROVER_NOTICE_WIDTH;
    }
    if (rover->show_impacts && mode == NULL) {
        mode = rover->impact_notice_s > 0 ? rover->impact_label : "IMPACT - READY";
        panel.width = ROVER_NOTICE_WIDTH;
    }
    if (mode == NULL)
        mode = rover_camera_label(rover);
    render_status_t status = render_draw_hud_rect(&rover->renderer, view, panel,
                                                   ROVER_HUD_BACKGROUND);
    if (status != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "HUD panel", (int)status);
    status = render_draw_hud_text(&rover->renderer, view, mode, label);
    if (status != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "HUD label", (int)status);
    return rover->show_impacts ? rover_draw_probes(rover, view) : ROVER_OK;
}

static rover_status_t rover_draw_probes(rover_t *rover, hud_view_t view)
{
    assert(rover && rover->show_impacts && rover->gate_event);
    rover_probe_t probe = {0};
    rover_readout_t text = {0};
    ROVER_TRY(rover_read_probe(rover, &probe));
    ROVER_TRY(rover_format_probe(&text, &probe));

    static const hud_rect_t panel = {.x = 16, .y = 48, .width = 304, .height = 40};
    static const hud_text_style_t gate = {
        .x = ROVER_PROBE_X_PX, .y = ROVER_PROBE_Y_PX,
        .pixel_size = ROVER_PROBE_SCALE, .color = {.x = 1, .y = 1, .z = 1}
    };
    static const hud_text_style_t ahead = {
        .x = ROVER_PROBE_X_PX, .y = ROVER_PROBE_Y_PX + ROVER_PROBE_LINE_PX,
        .pixel_size = ROVER_PROBE_SCALE, .color = {.x = 1, .y = 1, .z = 1}
    };
    renderer_t *renderer = &rover->renderer;
    render_status_t status = render_draw_hud_rect(renderer, view, panel, ROVER_HUD_BACKGROUND);
    if (status != RENDER_OK)
        return ROVER_ERR_DRAW;
    status = render_draw_hud_text(renderer, view, text.gate, gate);
    if (status != RENDER_OK)
        return ROVER_ERR_DRAW;
    status = render_draw_hud_text(renderer, view, text.ahead, ahead);
    return status == RENDER_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t rover_read_probe(const rover_t *rover, rover_probe_t *out)
{
    assert(rover && out && rover->show_impacts);
    size_t node = rover->demo.player.node;
    vec3_t origin = vec_zero();
    vec3_t forward = vec_zero();
    scene_status_t position = scene_world_position(&rover->scene, &origin, node);
    scene_status_t facing = scene_planar_forward(&rover->scene, &forward, node);
    if (position != SCENE_OK || facing != SCENE_OK)
        return ROVER_ERR_DRAW;

    physics_ray_t ray = {
        .start = origin, .delta = vec_scale(forward, ROVER_LOOK_M),
        .ignore_node = node, .ignore_triggers = true
    };
    physics_status_t status = physics_cast_segment_hit(&out->hit, &rover->physics, ray);
    if (status != PHYSICS_OK)
        return ROVER_ERR_DRAW;
    physics_sphere_t area = {.center = origin, .radius_m = ROVER_NEAR_M, .ignore_node = node};
    physics_overlaps_t nearby = {0};
    status = physics_overlap_sphere(&nearby, &rover->physics, area);
    /* A count-only probe has no output slots, so any match reports FULL. */
    if (status != PHYSICS_OK && status != PHYSICS_ERR_FULL)
        return ROVER_ERR_DRAW;
    out->nearby = nearby.count;
    out->crossing = rover->gate_event;
    return ROVER_OK;
}

static rover_status_t rover_format_probe(rover_readout_t *out, const rover_probe_t *probe)
{
    assert(out && probe && probe->crossing);
    /* snprintf returns int, including a negative result on failure. */
    int length = snprintf(out->gate, sizeof(out->gate), "GATE %s  NEAR %zu",
                          probe->crossing, probe->nearby);
    if (!rover_is_complete_line(length, sizeof(out->gate)))
        return ROVER_ERR_DRAW;
    if (nn_ref_is_none(probe->hit.body)) {
        length = snprintf(out->ahead, sizeof(out->ahead), "HIT CLEAR");
    } else {
        vec3_t normal = probe->hit.normal;
        length = snprintf(out->ahead, sizeof(out->ahead), "HIT %zu NORMAL %.2f %.2f %.2f",
                          probe->hit.body.slot, normal.x, normal.y, normal.z);
    }
    if (!rover_is_complete_line(length, sizeof(out->ahead)))
        return ROVER_ERR_DRAW;
    return ROVER_OK;
}

static bool rover_is_complete_line(int length, size_t capacity)
{
    return length >= 0 && (size_t)length < capacity;
}

static rover_status_t rover_open_window(rover_t *rover, bool grab_mouse)
{
    window_cfg_t cfg = {
        .title = "nn3d rover",
        .width_px = ROVER_WINDOW_W,
        .height_px = ROVER_WINDOW_H,
        .grab_mouse = grab_mouse
    };

    window_status_t opened = window_create(&rover->window, cfg);
    if (opened != WINDOW_OK)
        return rover_report(ROVER_ERR_WINDOW, window_last_error(), (int)opened);
    return ROVER_OK;
}

static rover_status_t rover_boot(rover_t *rover, bool interactive)
{
    rover->render_alpha = 1;
    ROVER_TRY(rover_boot_engine(rover));
    ROVER_TRY(rover_boot_demo(rover));
    if (interactive) {
        rover_status_t status = rover_load_settings(rover);
        if (status == ROVER_ERR_SETTINGS)
            rover_disable_settings(rover);
        else if (status != ROVER_OK)
            return status;
    }
    rover->prev_ns = host_ticks_ns();
    rover->titled_chase = !demo_is_chasing(&rover->demo);
    rover_retitle(rover);
    return ROVER_OK;
}

static rover_status_t rover_load_settings(rover_t *rover)
{
    assert(rover && rover->settings_path[0] == 0);
    char directory[PATH_BYTES] = {0};
    if (host_user_path(directory, sizeof(directory), "nn3d", "rover") != HOST_OK)
        return ROVER_ERR_SETTINGS;
    if (path_join(rover->settings_path, PATH_BYTES, directory, "settings.txt") != PATH_OK)
        return ROVER_ERR_SETTINGS;
    char text[ROVER_SETTINGS_BYTES] = {0};
    size_t bytes = 0;
    if (host_read_file(text, &bytes, sizeof(text), rover->settings_path) != HOST_OK)
        return ROVER_ERR_SETTINGS;

    char mode[sizeof(ROVER_CHASE)] = {0};
    settings_field_t field = rover_camera_field(mode, demo_is_chasing(&rover->demo));
    settings_schema_t schema = {.fields = &field, .count = 1};
    size_t line = 0;
    settings_status_t status = settings_parse(schema, &line, text, bytes);
    if (status != SETTINGS_OK) {
        fprintf(stderr, "rover: settings.txt line %zu (status %d)\n", line, (int)status);
        return ROVER_ERR_SETTINGS;
    }
    demo_status_t applied = demo_set_chase(&rover->demo, strcmp(mode, ROVER_CHASE) == 0);
    if (applied != DEMO_OK)
        return rover_report(ROVER_ERR_BOOT, "restore camera", (int)applied);
    return ROVER_OK;
}

static rover_status_t rover_save_settings(const rover_t *rover)
{
    assert(rover && rover->settings_path[0]);
    char mode[sizeof(ROVER_CHASE)] = {0};
    settings_field_t field = rover_camera_field(mode, demo_is_chasing(&rover->demo));
    settings_schema_t schema = {.fields = &field, .count = 1};
    char text[ROVER_SETTINGS_BYTES] = {0};
    size_t bytes = 0;
    if (settings_format(schema, text, &bytes, sizeof(text)) != SETTINGS_OK)
        return ROVER_ERR_SETTINGS;
    if (host_write_file(rover->settings_path, text, bytes) != HOST_OK)
        return ROVER_ERR_SETTINGS;
    return ROVER_OK;
}

static settings_field_t rover_camera_field(char *mode, bool chase)
{
    static const settings_rule_t rules[] = {{.key = "camera", .is_valid = rover_is_camera_mode}};
    assert(mode && sizeof(ROVER_FREE) <= sizeof(ROVER_CHASE));
    const char *name = chase ? ROVER_CHASE : ROVER_FREE;
    memcpy(mode, name, strlen(name) + 1);
    return (settings_field_t){.rule = rules, .value = mode, .capacity = sizeof(ROVER_CHASE)};
}

static bool rover_is_camera_mode(const char *mode)
{
    assert(mode);
    return strcmp(mode, ROVER_CHASE) == 0 || strcmp(mode, ROVER_FREE) == 0;
}

static void rover_disable_settings(rover_t *rover)
{
    assert(rover);
    rover->settings_path[0] = 0;
    fprintf(stderr, "rover: settings unavailable, camera changes apply to this session only\n");
}

static rover_status_t rover_boot_engine(rover_t *rover)
{
    timestep_cfg_t pace = {
        .step_s = ROVER_STEP_S,
        .max_frame_s = ROVER_FRAME_MAX_S,
        .max_steps = (size_t)ROVER_MAX_STEPS
    };

    bool started = scene_init(&rover->scene) == SCENE_OK
                && physics_init(&rover->physics, &rover->scene) == PHYSICS_OK
                && timestep_init(&rover->timestep, pace) == TIMESTEP_OK;
    if (!started)
        return rover_report(ROVER_ERR_BOOT, "engine start", 0);

    render_status_t rendered = render_init(&rover->renderer);
    if (rendered != RENDER_OK)
        return rover_report(ROVER_ERR_BOOT, "renderer", (int)rendered);
    rover->renderer_ready = true;
    return ROVER_OK;
}

static rover_status_t rover_boot_demo(rover_t *rover)
{
    char *assets = rover->asset_root;

    if (path_join(assets, (size_t)PATH_BYTES, host_base_path(), ROVER_ASSET_DIR) != PATH_OK)
        return rover_report(ROVER_ERR_BOOT, "asset path", 0);

    demo_host_t host = {
        .scene = &rover->scene,
        .physics = &rover->physics,
        .camera = &rover->camera,
        .control = &rover->control,
        .input = &rover->input,
        .asset_root = assets
    };
    demo_status_t loaded = demo_init(&rover->demo, host);
    if (loaded != DEMO_OK) {
        fprintf(stderr, "rover: assets expected under %s\n", assets);
        return rover_report(ROVER_ERR_BOOT, "demo", (int)loaded);
    }
    return ROVER_OK;
}

static rover_status_t rover_report(rover_status_t status, const char *what, int code)
{
    fprintf(stderr, "rover: %s failed (status %d)\n", what, code);
    return status;
}

static float rover_elapsed_s(rover_t *rover)
{
    uint64_t now_ns = host_ticks_ns();
    float elapsed_s = (float)(now_ns - rover->prev_ns) / ROVER_NS_PER_S;

    rover->prev_ns = now_ns;
    return elapsed_s;
}

static rover_status_t rover_simulate(rover_t *rover, float frame_s)
{
    size_t steps = 0;

    ROVER_TRY(rover_update_impacts(rover, frame_s));
    if (timestep_advance(&rover->timestep, &steps, frame_s) != TIMESTEP_OK)
        return rover_report(ROVER_ERR_STEP, "timestep", 0);
    ROVER_TRY(rover_from_demo(demo_begin_frame(&rover->demo)));
    rover->render_alpha = timestep_alpha(&rover->timestep);
    for (size_t step = 0; step < steps; step++) {
        if (scene_snapshot(&rover->scene) != SCENE_OK)
            return ROVER_ERR_STEP;
        ROVER_TRY(rover_from_demo(demo_substep(&rover->demo, ROVER_STEP_S)));
        const char *impact = rover_read_contacts(rover);
        if (impact != NULL) {
            ROVER_TRY(rover_hold_impact(rover, impact, steps - step - 1));
            break;
        }
    }
    return rover_from_demo(demo_finish_frame(&rover->demo, frame_s));
}

static rover_status_t rover_update_impacts(rover_t *rover, float frame_s)
{
    assert(rover && frame_s >= 0);
    if (rover->impact_notice_s > 0)
        rover->impact_notice_s -= frame_s;
    bool toggle = input_is_pressed(&rover->input, DEMO_ACTION_IMPACTS);
    if (!toggle && !input_is_pressed(&rover->input, DEMO_ACTION_RESET))
        return ROVER_OK;
    bool enable = rover->show_impacts != toggle;
    if (rover->show_impacts)
        ROVER_TRY(rover_remove_gate(rover));
    if (enable)
        ROVER_TRY(rover_add_gate(rover));
    rover->impact_notice_s = 0;
    if (timestep_hold(&rover->timestep, 0, ROVER_HOLD_STEPS) != TIMESTEP_OK)
        return ROVER_ERR_STEP;
    return ROVER_OK;
}

static rover_status_t rover_add_gate(rover_t *rover)
{
    assert(rover && !rover->show_impacts);
    nn_ref_t player = NN_REF_NONE;
    physics_status_t captured = physics_capture_ref(&rover->physics, &player,
                                                    rover->demo.player.body);
    if (captured != PHYSICS_OK)
        return ROVER_ERR_STEP;
    size_t node = NN_NONE;
    scene_status_t added = scene_add(&rover->scene, &node, NN_NONE);
    if (added != SCENE_OK)
        return ROVER_ERR_STEP;
    nn_ref_t root = NN_REF_NONE;
    scene_status_t saved = scene_capture_ref(&rover->scene, &root, node);
    rover_status_t status = ROVER_ERR_STEP;
    if (saved == SCENE_OK)
        status = rover_attach_gate(rover, node);
    if (status != ROVER_OK) {
        scene_status_t released = scene_remove(&rover->scene, node);
        if (released != SCENE_OK)
            return rover_report(ROVER_ERR_STEP, "remove gate", (int)released);
        return status;
    }
    rover->gate_node = root;
    rover->gate_player = player;
    rover->gate_event = "READY";
    rover->show_impacts = true;
    return ROVER_OK;
}

static rover_status_t rover_attach_gate(rover_t *rover, size_t node)
{
    assert(rover && !rover->show_impacts && node != NN_NONE);
    vec3_t centre = vec_add(rover->demo.player.spawn, ROVER_GATE_OFFSET);
    scene_status_t placed = scene_set_position_immediate(&rover->scene, node, centre);
    if (placed != SCENE_OK)
        return ROVER_ERR_STEP;
    physics_desc_t gate = {
        .node = node, .shape = PHYSICS_SHAPE_AABB, .half_m = ROVER_GATE_HALF, .trigger = true
    };
    size_t body = NN_NONE;
    physics_status_t added = physics_add(&rover->physics, &body, gate);
    if (added != PHYSICS_OK)
        return ROVER_ERR_STEP;
    physics_status_t saved = physics_capture_ref(&rover->physics, &rover->gate_body, body);
    if (saved == PHYSICS_OK)
        return ROVER_OK;
    physics_status_t removed = physics_remove(&rover->physics, body);
    if (removed != PHYSICS_OK)
        return rover_report(ROVER_ERR_STEP, "remove trigger", (int)removed);
    return ROVER_ERR_STEP;
}

static rover_status_t rover_remove_gate(rover_t *rover)
{
    assert(rover && rover->show_impacts);
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    scene_status_t root = scene_resolve_ref(&rover->scene, &node, rover->gate_node);
    physics_status_t gate = physics_resolve_ref(&rover->physics, &body, rover->gate_body);
    if (root != SCENE_OK || gate != PHYSICS_OK)
        return ROVER_ERR_STEP;
    /* The scene can refuse a root with children. Keep its trigger alive in that case. */
    scene_status_t released = scene_remove(&rover->scene, node);
    if (released != SCENE_OK)
        return ROVER_ERR_STEP;
    physics_status_t removed = physics_remove(&rover->physics, body);
    if (removed != PHYSICS_OK)
        return ROVER_ERR_STEP;
    rover->gate_node = NN_REF_NONE;
    rover->gate_body = NN_REF_NONE;
    rover->gate_player = NN_REF_NONE;
    rover->gate_event = NULL;
    rover->show_impacts = false;
    return ROVER_OK;
}

static const char *rover_read_contacts(rover_t *rover)
{
    assert(rover);
    if (!rover->show_impacts)
        return NULL;
    const physics_report_t *report = &rover->physics.report;
    const char *impact = NULL;
    for (size_t i = 0; i < report->count; i++) {
        const physics_event_t *event = &report->events[i];
        rover_track_crossing(rover, event);
        if (impact == NULL)
            impact = rover_impact_label(event, rover->gate_player);
    }
    return impact;
}

static void rover_track_crossing(rover_t *rover, const physics_event_t *event)
{
    assert(rover && rover->show_impacts && event);
    if (!rover_is_same_ref(event->a, rover->gate_body) ||
        !rover_is_same_ref(event->b, rover->gate_player))
        return;
    if (event->kind == PHYSICS_TRIGGER_BEGIN)
        rover->gate_event = "BEGIN";
    else if (event->kind == PHYSICS_TRIGGER_END)
        rover->gate_event = "END";
}

static const char *rover_impact_label(const physics_event_t *event, nn_ref_t player)
{
    assert(event && !nn_ref_is_none(player));
    if (event->kind != PHYSICS_CONTACT || event->approach_mps < ROVER_IMPACT_MPS)
        return NULL;
    if (!rover_is_same_ref(event->a, player) && !rover_is_same_ref(event->b, player))
        return NULL;
    return nn_ref_is_none(event->b) ? "IMPACT - LAND" : "IMPACT - PROP";
}

static bool rover_is_same_ref(nn_ref_t left, nn_ref_t right)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static rover_status_t rover_hold_impact(rover_t *rover, const char *label, size_t pending)
{
    /* A frame has at most ROVER_MAX_STEPS - 1 intervals left after the impact. */
    _Static_assert(ROVER_HOLD_STEPS >= ROVER_MAX_STEPS - 1, "hold covers the current batch");
    assert(rover && label && pending <= ROVER_HOLD_STEPS);
    size_t remaining = ROVER_HOLD_STEPS - pending;
    if (scene_snapshot(&rover->scene) != SCENE_OK ||
        timestep_hold(&rover->timestep, remaining, ROVER_HOLD_STEPS) != TIMESTEP_OK)
        return ROVER_ERR_STEP;
    rover->impact_label = label;
    rover->impact_notice_s = ROVER_IMPACT_NOTICE_S;
    return ROVER_OK;
}

static rover_status_t rover_from_demo(demo_status_t status)
{
    if (status != DEMO_OK)
        return rover_report(ROVER_ERR_STEP, "simulation", (int)status);
    return ROVER_OK;
}

static void rover_retitle(rover_t *rover)
{
    char title[ROVER_TITLE_BYTES] = {0};
    bool chase = demo_is_chasing(&rover->demo);
    bool colliders = demo_shows_colliders(&rover->demo);

    if (chase == rover->titled_chase && colliders == rover->titled_colliders)
        return;
    bool persistent = rover->settings_path[0] && host_storage_persistent();
    int32_t bytes = snprintf(title, sizeof(title), "nn3d rover  %s  colliders %s  settings %s",
                             chase ? ROVER_CHASE : ROVER_FREE, colliders ? "on" : "off",
                             persistent ? "persistent" : "session-only");
    if (bytes < 0 || (size_t)bytes >= sizeof(title))
        return;
    window_set_title(rover->window, title);
    rover->titled_chase = chase;
    rover->titled_colliders = colliders;
}
