/* rover.c: owns the window, the engine objects, and the fixed-step frame. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "convoy.h"
#include "nn3d/host.h"
#include "nn3d/hud.h"
#include "nn3d/path.h"
#include "rover.h"

enum {
    ROVER_WINDOW_W = 1280,
    ROVER_WINDOW_H = 720,
    ROVER_MAX_STEPS = 5,
    ROVER_HOLD_STEPS = 4,
    ROVER_PROBE_BYTES = 64,
    ROVER_PANEL_MARGIN_PX = 16,
    ROVER_PANEL_WIDTH_PX = 180,
    ROVER_PANEL_HEIGHT_PX = 30,
    ROVER_PANEL_GAP_PX = 2,
    ROVER_LABEL_INSET_X_PX = 8,
    ROVER_LABEL_PADDING_PX = 2 * ROVER_LABEL_INSET_X_PX,
    ROVER_LABEL_INSET_Y_PX = 7,
    ROVER_LABEL_SCALE = 3,
    ROVER_PANEL_Y_PX = ROVER_PANEL_MARGIN_PX + ROVER_PANEL_HEIGHT_PX + ROVER_PANEL_GAP_PX,
    ROVER_PROBE_X_PX = ROVER_PANEL_MARGIN_PX + ROVER_LABEL_INSET_X_PX,
    ROVER_PROBE_Y_PX = ROVER_PANEL_Y_PX + ROVER_LABEL_INSET_Y_PX,
    ROVER_PROBE_LINE_PX = 16,
    ROVER_PROBE_SCALE = 2,
    ROVER_PROBES_WIDTH_PX = 304,
    ROVER_PROBES_HEIGHT_PX = 40,
    ROVER_CONVOY_OFFSET_PX = 60, /* Both link rows end at y = 106. */
    ROVER_TITLE_BYTES = 128,
    ROVER_COUNTER_BYTES = 64,
    ROVER_UPLOAD_ESTIMATE_NS = 1000000,
    ROVER_PAGE_BYTES = 32 * 1024,
    ROVER_RESIDENT_BYTES = 44 * 1024,
    ROVER_CLOCK_BYTES = 16,
    ROVER_PROBES_PER_DRAW = 3
};

/* Linear colours for a clear day, with warmer light near the horizon. */
static const daylight_key_t ROVER_SKY[] = {
    {.hour = 0, .colors = {.zenith = {0.003f, 0.006f, 0.012f}, .horizon = {0.01f, 0.02f, 0.04f},
                           .ground = {0.004f, 0.004f, 0.006f}, .falloff_per_m = 0.15f}},
    {.hour = 6, .colors = {.zenith = {0.07f, 0.1f, 0.22f}, .horizon = {0.6f, 0.28f, 0.21f},
                           .ground = {0.04f, 0.03f, 0.02f}, .sun = {1, 0.6f, 0.32f},
                           .intensity = 1, .falloff_per_m = 0.12f}},
    {.hour = 12, .colors = {.zenith = {0.18f, 0.36f, 0.78f}, .horizon = {0.65f, 0.8f, 0.94f},
                            .ground = {0.09f, 0.08f, 0.07f}, .sun = {1, 0.95f, 0.9f},
                            .intensity = 1.3f, .falloff_per_m = 0.08f}},
    {.hour = 18, .colors = {.zenith = {0.1f, 0.08f, 0.18f}, .horizon = {0.85f, 0.25f, 0.1f},
                            .ground = {0.045f, 0.025f, 0.02f}, .sun = {1, 0.4f, 0.15f},
                            .intensity = 1, .falloff_per_m = 0.12f}}
};

static const daylight_cfg_t ROVER_DAY = {
    .keys = ROVER_SKY, .count = sizeof(ROVER_SKY) / sizeof(ROVER_SKY[0]),
    .sunrise_hour = 6, .tilt_rad = 0.5f
};

/* Keep the worker glue out of the standard and thin web packages. */
#if defined(__EMSCRIPTEN__) && !defined(NN3D_ROVER_STREAM)
static const bool ROVER_STREAM_ENABLED = false;
#else
static const bool ROVER_STREAM_ENABLED = true;
#endif

static const float ROVER_LABEL_STEP = 22.0f;
static const float ROVER_FINE_PX = 100;
static const float ROVER_TRIM_PX = 32;
static const float ROVER_LEAN_PX = 60;
static const float ROVER_CULL_M = 38;
static const float ROVER_CULL_PX = 3;
static const float ROVER_LOOKAHEAD_S = 0.4f;
static const float ROVER_FINISH_REFLECTION = 0.35f;
static const appearance_t ROVER_RAIN = {
    .surface = {.albedo = 0.8f, .roughness = 0.65f, .dielectric_f0 = 0.025f},
    .lighting = {.sun = 0.62f, .sky = 1, .local = 1, .light_props = true},
    .water = {.tint = {0.48f, 0.72f, 0.87f}, .ripple = 0.18f},
    .image = {.contrast = 1.05f, .saturation = 0.86f}
};
static const surface_response_t ROVER_PAINT = {
    .albedo = 1, .roughness = 1, .dielectric_f0 = 0.04f
};
static const float ROVER_WET_ROUGHNESS = 0.48f;
static const float ROVER_SLAT_CUTOFF = 0.5f;
static const float ROVER_CRATE_OPACITY = 0.42f;
static const float ROVER_STEP_S = 1.0f / (float)ROVER_SIM_HZ;
static const float ROVER_FRAME_MAX_S = 0.25f;
static const float ROVER_LEAD_S = 0.25f;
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

static const uint32_t ROVER_BALANCED_SHADOW_TILE_PX = SHADOW_DEFAULT_SIZE / 2;

/* A pair of fixed lamps above the starting lane. Only sunlight casts shadows. */
static const light_t ROVER_LIGHTS[] = {
    {.type = LIGHT_POINT, .position = {-1.5f, 2.8f, 15}, .color = {1, 0.28f, 0.08f},
     .intensity = 8, .range_m = 6},
    {.type = LIGHT_SPOT, .position = {1.75f, 4.5f, 12}, .color = {0.1f, 0.45f, 1},
     .direction = {0, -1, 0}, .inner_rad = 0.25f, .outer_rad = 0.55f,
     .intensity = 28, .range_m = 7}
};

/* Put the lamp just ahead of the vehicle, over the starting lane. */
static const vec3_t ROVER_WORK_OFFSET = {.y = 1.75f, .z = -1};
static const light_t ROVER_WORK_LIGHT = {
    .type = LIGHT_POINT, .color = {1, 1, 1}, .range_m = 9, .intensity = 12
};
static const indirect_bake_t ROVER_PUSH_GRID = {.center = {0, 1, 11}, .spacing_m = 2};

/* A fixed amber wash near the left edge of the lane. The cool lamp and the
 * moving push crate belong to the live scene, so they never enter this bake. */
static const indirect_bake_t ROVER_GRID = {.center = {0, 1, 15}, .spacing_m = 3};
static const indirect_scene_t ROVER_STATIC_LIGHT = {
    .count = 1,
    .spheres = {{.center = {-2.5f, 3.3f, 15}, .radius_m = 1.2f,
                 .emission = {4, 0.9f, 0.08f}}}
};
static const indirect_scene_t ROVER_LIVE_LIGHT = {
    .count = 2,
    .spheres = {
        {.center = {0.6f, 3.4f, 12.5f}, .radius_m = 1.25f, .emission = {0.03f, 0.8f, 3}},
        [ROVER_PUSH_PROXY] = {.attached = true, .radius_m = 0.58f,
                              .albedo = {1, 0.5f, 0.2f},
                              .emission = {1, 0.15f, 0.02f}}
    }
};

static const float ROVER_BLOOM_STRENGTH = 0.18f;
static const hud_rect_t ROVER_EFFECT_PANEL = {
    .x = ROVER_PANEL_MARGIN_PX, .y = ROVER_PANEL_Y_PX,
    .width = ROVER_PANEL_WIDTH_PX, .height = ROVER_PANEL_HEIGHT_PX
};
static const hud_rect_t ROVER_TIMING_PANEL = {
    .x = ROVER_PANEL_MARGIN_PX, .width = 384, .height = 22
};
static const hud_text_style_t ROVER_TIMING_ROW = {
    .x = ROVER_PROBE_X_PX, .y = 6, .pixel_size = ROVER_PROBE_SCALE,
    .color = {.x = 1, .y = 1, .z = 1}
};
static const char ROVER_VIGNETTE[] =
    "in vec2 v_uv;\n"
    "uniform sampler2D u_scene;\n"
    "uniform vec2 u_resolution;\n"
    "out vec4 f_color;\n"
    "void main() {\n"
    "    vec2 p = (v_uv - 0.5) * u_resolution / u_resolution.y;\n"
    "    float gain = 1.0 - 0.6 * smoothstep(0.2, 0.9, length(p));\n"
    "    f_color = vec4(gain * texture(u_scene, v_uv).rgb, 1.0);\n"
    "}\n";

static const char ROVER_GRAYSCALE[] =
    "in vec2 v_uv;\n"
    "uniform sampler2D u_scene;\n"
    "out vec4 f_color;\n"
    "void main() {\n"
    "    vec4 scene = texture(u_scene, v_uv);\n"
    "    float luminance = dot(scene.rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "    f_color = vec4(vec3(luminance), scene.a);\n"
    "}\n";

/* Keep the optional lane lamps alongside the moving light for the entire draw. */
struct rover_bounce {
    indirect_probes_t probes;
    light_t lights[1 + sizeof(ROVER_LIGHTS) / sizeof(ROVER_LIGHTS[0])];
    bool amber;
};

typedef struct {
    physics_segment_hit_t hit;
    size_t nearby;
    const char *crossing;
} rover_probe_t;

typedef struct {
    char gate[ROVER_PROBE_BYTES];
    char ahead[ROVER_PROBE_BYTES];
} rover_readout_t;

/* Interpolate the presentation scene before checking chase camera clearance. */
static rover_status_t rover_prepare_view(rover_t *rover);

/* Advance the diffuse field from the displayed vehicle lamp near the push crate. */
static rover_status_t rover_apply_bounce(rover_t *rover, render_pass_t *pass);

/* Create the field on first use and borrow it until this frame is drawn. */
static rover_status_t rover_apply_turf(rover_t *rover, render_pass_t *pass);

/* Draw with the chosen scene quality. The drawable and HUD keep their native sizes. */
static rover_status_t rover_draw_scene(rover_t *rover, render_pass_t *pass);

/* Limit expensive effects for the current quality while retaining the requested settings. */
static void rover_limit_quality(render_pass_t *pass, quality_level_t level);

/* Attach the optional sky for this draw. Report invalid clock data as ROVER_ERR_DRAW. */
static rover_status_t rover_apply_daylight(const demo_t *demo, daylight_t *out,
                                           render_pass_t *pass);

/* Configure the optional game stage in caller-owned storage. Compile only on first use. */
static rover_status_t rover_prepare_bloom(rover_t *rover, render_pass_t *pass,
                                           render_stage_t *stage);

/* Borrow a static label for the selected preset. Off has no label. */
static const char *rover_select_bloom_label(const rover_t *rover);

/* Return a static feedback label for F9, or NULL if all preview filters are off. */
static const char *rover_select_filter_label(const rover_t *rover);

/* Open two optional pages once. The ordinary crate stays drawable during loading. */
static rover_status_t rover_open_pages(rover_t *rover);

/* Use the player's velocity only for the moving chase view. The pass is borrowed. */
static mesh_stream_frame_t rover_step_pages(rover_t *rover, const render_pass_t *pass);

/* Configure the shared descriptor for this frame's visible crates. */
static rover_status_t rover_crate_detail(rover_t *rover);

/* Apply the queue preview only to this frame's interpolated drawables. */
static rover_status_t rover_queue_preview(rover_t *rover);

/* Give a visible, stationary crate slatted sides and mesh levels in presentation. */
static rover_status_t rover_set_crate(rover_t *rover, size_t node);

/* Count visible crates by submitted level. Requires ROVER_LOD_BOX + 1 zeroed counters. */
static void rover_count_crates(const rover_t *rover, size_t *counts);

/* Format the active preview counters in the required buffer. Fail on truncation. */
static rover_status_t rover_counter_label(const rover_t *rover, char *out, size_t capacity);

/* Choose the HUD label by priority. Widen the panel for shadow and impact notices. */
static const char *rover_hud_label(const rover_t *rover, hud_rect_t *panel, const char *mode);

/* Combine the enabled previews in a borrowed empty buffer. Fail on truncation. */
static rover_status_t rover_preview_label(const rover_t *rover, char *out, size_t capacity);

/* Collect the frame's scene, lighting and filter inputs. */
static render_pass_t rover_prepare_pass(const rover_t *rover, bool colliders);

/* Shade only the presentation graph, leaving simulation and authored finishes intact. */
static rover_status_t rover_wet_track(rover_t *rover, render_pass_t *pass);

/* Draw the pause menu or the active HUD. Propagate the first failed draw. */
static rover_status_t rover_draw_hud(rover_t *rover, hud_view_t view);

/* Draw the highest-priority notice or active previews on the first HUD row. */
static rover_status_t rover_draw_mode(rover_t *rover, hud_view_t view);

/* Select the shared label style at the inset of a Rover panel. */
static hud_text_style_t rover_label_style(hud_rect_t panel);

/* Draw a single label on a live rover. Text is borrowed, non-NULL. Fails with ROVER_ERR_DRAW. */
static rover_status_t rover_draw_notice(rover_t *rover, hud_view_t view, hud_rect_t panel,
                                        const char *text);

/* Draw enabled effects below the optional probe. Reports renderer failures. */
static rover_status_t rover_draw_effects(rover_t *rover, hud_view_t view);

/* Draw requested stage times at the first clear row below the other labels. */
static rover_status_t rover_draw_stage_times(rover_t *rover, hud_view_t view, float y);

/* Draw a borrowed label. Report renderer failures as ROVER_ERR_DRAW. */
static rover_status_t rover_draw_label(renderer_t *renderer, hud_view_t view,
                                       const char *text, hud_text_style_t style);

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
static rover_status_t rover_boot(rover_t *rover, rover_options_t options);

/* Initializes input, scene, physics, timestep, and the renderer. */
static rover_status_t rover_boot_engine(rover_t *rover);

/* Loads the demo from the assets directory beside the program. The path
 * is kept in the rover because the demo borrows it. */
static rover_status_t rover_boot_demo(rover_t *rover, rover_options_t options);

/* Prints what failed and its status code, then returns status. */
static rover_status_t rover_report(rover_status_t status, const char *what, int code);

/* Runs the frame's input pass, the fixed steps that are due, and the
 * camera pass. Fails with ROVER_ERR_STEP. */
static rover_status_t rover_simulate(rover_t *rover, float frame_s);

/* Run the selected simulation for one fixed step. Propagate step failures. */
static rover_status_t rover_step(rover_t *rover);

/* Add one shake for a hard terrain contact on the followed rover. */
static rover_status_t rover_landing_motion(rover_t *rover);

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

/* The camera and the impact display use the same approach speed threshold. */
static bool rover_is_hard_contact(const physics_event_t *event);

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

rover_status_t rover_init(rover_t *rover, rover_options_t options)
{
    if (rover == NULL)
        return ROVER_ERR_ARG;
    memset(rover, 0, sizeof(*rover));
    rover->gate_node = NN_REF_NONE;
    rover->gate_body = NN_REF_NONE;
    rover->gate_player = NN_REF_NONE;

    rover_status_t status = rover_open_window(rover, options.interactive);
    if (status == ROVER_OK)
        status = rover_boot(rover, options);
    if (status != ROVER_OK)
        rover_deinit(rover);
    return status;
}

rover_status_t rover_enable_multiplayer(rover_t *rover)
{
    if (!rover || rover->convoy || rover->pause.open)
        return ROVER_ERR_ARG;
    return convoy_create(&rover->convoy, &rover->demo, ROVER_STEP_S);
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

rover_status_t rover_attach_push_proxy(const rover_t *rover, indirect_t *light)
{
    if (!rover || !light || light->scene.count <= ROVER_PUSH_PROXY)
        return ROVER_ERR_ARG;
    size_t push = rover->demo.course.push_prop;
    nn_ref_t *node = &light->scene.spheres[ROVER_PUSH_PROXY].node;
    *node = NN_REF_NONE;
    if (push < rover->demo.course.prop_count &&
        scene_capture_ref(&rover->scene, node, rover->demo.props[push].node) != SCENE_OK)
        return ROVER_ERR_BOOT;
    return ROVER_OK;
}

rover_status_t rover_enable_indirect(rover_t *rover, rover_indirect_t options)
{
    if (!rover || !rover->renderer_ready)
        return ROVER_ERR_ARG;
    indirect_t light = {0};
    if (rover->bounce)
        return ROVER_ERR_ARG;
    if (options.baked && !options.probes) {
        if (indirect_bake(&rover->field, &ROVER_STATIC_LIGHT, ROVER_GRID) != INDIRECT_OK)
            return ROVER_ERR_BOOT;
        light.baked = 1;
        light.field = &rover->field;
    }
    if (options.live || options.reflection) {
        light.scene = ROVER_LIVE_LIGHT;
        ROVER_TRY(rover_attach_push_proxy(rover, &light));
        light.live = options.live ? 1 : 0;
        light.reflection = options.reflection ? 1 : 0;
    }
    if (options.reflection)
        ROVER_TRY(rover_from_demo(demo_set_metal(&rover->demo, true)));
    if (options.probes) {
        rover->bounce = calloc(1, sizeof(*rover->bounce));
        if (!rover->bounce)
            return ROVER_ERR_BOOT;
        struct rover_bounce *bounce = rover->bounce;
        bounce->amber = options.baked;
        memcpy(bounce->lights + 1, ROVER_LIGHTS, sizeof(ROVER_LIGHTS));
    }
    rover->indirect = light;
    return ROVER_OK;
}

void rover_deinit(rover_t *rover)
{
    if (rover == NULL || rover->window == NULL)
        return;
    free(rover->bounce);
    rover->bounce = NULL;
    rover_login_deinit(&rover->login);
    turf_destroy(rover->turf);
    rover->turf = NULL;
    convoy_destroy(rover->convoy);
    rover->convoy = NULL;
    render_post_deinit(&rover->vignette);
    render_post_deinit(&rover->grayscale);
    if (ROVER_STREAM_ENABLED)
        mesh_stream_destroy(rover->pages);
    rover->pages = NULL;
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
    bool paused = rover->pause.open;
    *out_quit = input_has_quit(in) || (!paused && input_is_pressed(in, DEMO_ACTION_QUIT));
    if (*out_quit)
        return ROVER_OK;
    convoy_latch(rover->convoy, in);
    bool chase = demo_is_chasing(&rover->demo);
    bool rebound = false;
    float elapsed_s = rover_elapsed_s(rover);
    if (!rover->convoy)
        ROVER_TRY(rover_pause_step(rover, &rebound, elapsed_s));
    bool playing = !paused && !rover->pause.open;
    if (playing || rover->login.live)
        ROVER_TRY(rover_login_step(&rover->login, playing ? in : NULL));
    if (playing)
        ROVER_TRY(rover_simulate(rover, elapsed_s));
    rover_update_settings(rover, chase, demo_is_chasing(&rover->demo), rebound);
    ROVER_TRY(rover_draw(rover, demo_shows_colliders(&rover->demo)));
    if (rover->warm_limit_ns)
        rover_warm_detail(rover, &rover->renderer.stats, host_ticks_ns() - rover->prev_ns);
    window_swap(rover->window);
    rover_retitle(rover);
    return ROVER_OK;
}

void rover_warm_detail(rover_t *rover, const perf_render_t *draw, uint64_t cpu_ns)
{
    if (!rover || !draw || !rover->warm_limit_ns)
        return;
    demo_t *demo = &rover->demo;
    bool unsupported = !rover->pause.open && !draw->stages_requested && !draw->gpu_supported;
    if (unsupported || demo->show_queue ||
        (!demo->staged_trim.vertices && !demo->staged_fine.vertices)) {
        rover->warm_limit_ns = 0;
        return;
    }

    uint64_t limit = rover->pause.open ? 0 : rover->warm_limit_ns;
    gpu_schedule_t *uploads = &rover->uploads;
    if (gpu_schedule_begin(uploads, draw, cpu_ns, limit) != GPU_SCHEDULE_OK ||
        gpu_schedule_claim(uploads, ROVER_UPLOAD_ESTIMATE_NS) != GPU_SCHEDULE_OK)
        return;

    /* Only the first request also creates the small cutout texture. */
    bool fine = !demo->staged_trim.vertices;
    demo_status_t status = demo_load_detail(demo, fine, false);
    if (status != DEMO_OK || !demo->staged_fine.vertices)
        rover->warm_limit_ns = 0;
    if (status != DEMO_OK)
        fprintf(stderr, "rover: optional detail upload failed (%d)\n", (int)status);
}

rover_status_t rover_tick(rover_t *rover)
{
    if (rover == NULL)
        return ROVER_ERR_ARG;
    ROVER_TRY(rover_from_demo(demo_begin_frame(&rover->demo, ROVER_STEP_S)));
    rover->render_alpha = 1;
    ROVER_TRY(rover_step(rover));
    return rover_from_demo(demo_finish_frame(&rover->demo, ROVER_STEP_S));
}

rover_status_t rover_draw(rover_t *rover, bool colliders)
{
    if (rover == NULL)
        return ROVER_ERR_ARG;

    ROVER_TRY(rover_prepare_view(rover));
    render_pass_t pass = rover_prepare_pass(rover, colliders);
    if (rover->bounce)
        ROVER_TRY(rover_apply_bounce(rover, &pass));
    const indirect_t *light = &rover->indirect;
    if (light->field || light->scene.count)
        pass.indirect = light;
    if (rover->demo.show_grass)
        ROVER_TRY(rover_apply_turf(rover, &pass));
    pennant_status_t flag = pennant_present(&rover->demo.pennant, &pass, rover->render_alpha);
    if (flag != PENNANT_OK)
        return rover_report(ROVER_ERR_DRAW, "pennant pose", (int)flag);
    window_drawable_size(rover->window, &pass.width_px, &pass.height_px);
    daylight_t day = {0};
    ROVER_TRY(rover_apply_daylight(&rover->demo, &day, &pass));
    if (rover->demo.wet_track)
        ROVER_TRY(rover_wet_track(rover, &pass));
    render_stage_t stage = {0};
    ROVER_TRY(rover_prepare_bloom(rover, &pass, &stage));
    ROVER_TRY(rover_draw_scene(rover, &pass));
    hud_view_t view = { .width_px = pass.width_px, .height_px = pass.height_px,
                        .scale = window_display_scale(rover->window) };
    ROVER_TRY(rover_draw_hud(rover, view));
    if (rover->convoy)
        return convoy_draw(rover->convoy, &rover->renderer, view);
    return ROVER_OK;
}

float rover_elapsed_s(rover_t *rover)
{
    assert(rover);
    uint64_t now_ns = host_ticks_ns();
    float elapsed_s = (float)(now_ns - rover->prev_ns) / ROVER_NS_PER_S;

    rover->prev_ns = now_ns;
    return elapsed_s;
}

static render_pass_t rover_prepare_pass(const rover_t *rover, bool colliders)
{
    assert(rover != NULL);
    demo_filter_preset_t filter = demo_select_filter(rover->demo.filter);
    return (render_pass_t){
        .local_lights = {
            .lights = ROVER_LIGHTS,
            .count = rover->demo.lights ? sizeof(ROVER_LIGHTS) / sizeof(ROVER_LIGHTS[0]) : 0
        },
        .samples = filter.samples,
        .fxaa = filter.fxaa,
        .scene = &rover->presentation,
        .hybrid_reflections = rover->demo.host.hybrid_reflections,
        .planar = rover->demo.host.planar ? &rover->demo.mirror : NULL,
        .camera = &rover->camera,
        .sky = &rover->demo.sky,
        .physics = &rover->physics,
        .env = demo_env(&rover->demo),
        .post = render_post_is_live(&rover->grayscale) ? &rover->grayscale : NULL,
        .force_rgba8 = demo_preset(rover->demo.output).force_rgba8,
        .draw_colliders = colliders
    };
}

static rover_status_t rover_wet_track(rover_t *rover, render_pass_t *pass)
{
    assert(rover && pass && rover->demo.wet_track);
    const demo_t *demo = &rover->demo;
    scene_t *scene = &rover->presentation;
    size_t track = demo->terrain_node;
    size_t player = demo->player.node;
    if (track >= scene->count || player >= scene->count || !scene->nodes[track].occupied ||
        !scene->nodes[player].occupied)
        return ROVER_ERR_DRAW;
    scene_material_t ground = scene->nodes[track].material;
    ground.ggx = true;
    ground.roughness = ROVER_WET_ROUGHNESS;
    ground.water = true;
    scene_material_t paint = scene->nodes[player].material;
    paint.override_surface = true;
    paint.surface = ROVER_PAINT;
    if (scene_set_material(scene, track, ground) != SCENE_OK ||
        scene_set_material(scene, player, paint) != SCENE_OK)
        return ROVER_ERR_DRAW;
    if (pass->planar) {
        size_t panel = NN_NONE;
        if (scene_resolve_ref(scene, &panel, pass->planar->node) != SCENE_OK)
            return ROVER_ERR_DRAW;
        scene_material_t puddle = scene->nodes[panel].material;
        puddle.water = true;
        if (scene_set_material(scene, panel, puddle) != SCENE_OK)
            return ROVER_ERR_DRAW;
    }
    pass->appearance = &ROVER_RAIN;
    pass->time_s = demo->grass_time_s;
    if (!pass->daylight) {
        pass->reflection_probe = &demo->sky;
        pass->env.reflection_strength = ROVER_FINISH_REFLECTION;
    }
    return ROVER_OK;
}

static rover_status_t rover_prepare_view(rover_t *rover)
{
    assert(rover != NULL);
    if (scene_interpolate(&rover->scene, &rover->presentation, rover->render_alpha) != SCENE_OK)
        return ROVER_ERR_DRAW;
    if (rover->demo.show_queue)
        ROVER_TRY(rover_queue_preview(rover));
    camera_obstacles_t obstacles = { .world = &rover->physics, .terrain = &rover->demo.terrain };
    camera_status_t camera = camera_clamp_chase(&rover->camera, &rover->presentation, obstacles);
    if (camera != CAMERA_OK)
        return rover_report(ROVER_ERR_DRAW, "camera clearance", (int)camera);
    return ROVER_OK;
}

static rover_status_t rover_apply_bounce(rover_t *rover, render_pass_t *pass)
{
    assert(rover && rover->bounce && pass);
    struct rover_bounce *bounce = rover->bounce;
    const demo_t *demo = &rover->demo;
    const scene_t *display = pass->scene;
    size_t player = demo->player.node;
    if (player >= display->count || !display->nodes[player].occupied)
        return ROVER_ERR_DRAW;
    light_t lamp = ROVER_WORK_LIGHT;
    lamp.position = mat_mul_point(display->nodes[player].world, ROVER_WORK_OFFSET);
    bounce->lights[0] = lamp;
    pass->local_lights.lights = bounce->lights;
    pass->local_lights.count++;
    indirect_source_t source = {.grid = ROVER_PUSH_GRID, .light_count = 1, .lights = {lamp}};
    if (bounce->amber)
        source.scene = ROVER_STATIC_LIGHT;
    size_t push = demo->course.push_prop;
    if (push < demo->course.prop_count) {
        indirect_sphere_t surface = ROVER_LIVE_LIGHT.spheres[ROVER_PUSH_PROXY];
        surface.attached = false;
        surface.emission = vec_zero();
        if (scene_world_position(display, &surface.center, demo->props[push].node) != SCENE_OK)
            return ROVER_ERR_DRAW;
        source.scene.spheres[source.scene.count++] = surface;
    }
    indirect_probes_t *probes = &bounce->probes;
    if (indirect_refresh(probes, &source, ROVER_PROBES_PER_DRAW) != INDIRECT_OK)
        return ROVER_ERR_DRAW;
    if (probes->field.spacing_m > 0) {
        rover->indirect.field = &probes->field;
        rover->indirect.baked = 1;
    }
    return ROVER_OK;
}

static rover_status_t rover_apply_turf(rover_t *rover, render_pass_t *pass)
{
    assert(rover && pass && rover->demo.show_grass);
    const demo_t *demo = &rover->demo;
    if (rover->turf == NULL) {
        turf_status_t status = turf_create(&rover->turf, demo);
        if (status != TURF_OK)
            return rover_report(ROVER_ERR_DRAW, "grass preview", (int)status);
    }
    assert(demo->terrain_node < rover->presentation.count);
    const scene_node_t *ground = &rover->presentation.nodes[demo->terrain_node];
    float fog = demo->daylight_active ? ground->material.fog_per_m : 0;
    turf_apply(rover->turf, pass, demo->grass_time_s, fog);
    if (!turf_present(rover->turf, &rover->presentation, &rover->renderer))
        return ROVER_ERR_DRAW;
    return ROVER_OK;
}

static rover_status_t rover_draw_scene(rover_t *rover, render_pass_t *pass)
{
    assert(rover && pass);
    static const char *const names[] = {
        [QUALITY_HIGH] = "high", [QUALITY_BALANCED] = "balanced", [QUALITY_LOW] = "low"
    };
    uint64_t budget = rover->quality.budget_ns;
    quality_level_t level = rover->quality.level;
    rover_limit_quality(pass, level);
#ifdef NN3D_ROVER_SHADOW_REGIONS
    /* Streamed detail may replace mesh contents under a reused GPU name. */
    if (!rover->stream_lod) {
        pass->env.shadow.cache_revision = 1;
        pass->env.shadow.cache_regions = true;
    }
#endif
    pass->measure_gpu = rover->warm_limit_ns && !rover->pause.open;
    render_status_t status = render_draw_adaptive(&rover->renderer, pass, &rover->quality,
                                                  rover->pause.open);
    if (status != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "draw", (int)status);
    if (ROVER_STREAM_ENABLED && rover->pages) {
        mesh_stream_frame_t frame = rover_step_pages(rover, pass);
        if (rover->lookahead && !rover->pause.open && frame.status == MESH_OK) {
            mesh_forecast_frame_t hint = mesh_stream_lookahead(rover->pages, pass,
                                                               host_ticks_ns(), ROVER_LEAD_S);
            if (hint.status != MESH_OK)
                rover->lookahead = false;
        }
        if (frame.status != MESH_OK)
            fprintf(stderr, "rover: using fallback for missing detail (%d)\n", (int)frame.status);
    }
    if (rover->quality.budget_ns != budget) {
        window_set_frame_budget(rover->window, rover->quality.budget_ns);
        fprintf(stderr, "rover: adaptive target 60 Hz\n");
    }
    if (rover->quality.level != level)
        fprintf(stderr, "rover: adaptive quality %s\n", names[rover->quality.level]);
    return ROVER_OK;
}

static void rover_limit_quality(render_pass_t *pass, quality_level_t level)
{
    assert(pass != NULL);
    if (level == QUALITY_HIGH)
        return;
    if (pass->samples) {
        pass->samples = 0;
        pass->fxaa = true;
    }
    shadow_cfg_t *shadow = &pass->env.shadow;
    if (shadow->cascades > SHADOW_MIN_CASCADES)
        shadow->cascades = SHADOW_MIN_CASCADES;
    if (level == QUALITY_LOW) {
        shadow->strength = 0;
        pass->env.bloom_strength = 0;
    } else if (shadow->strength > 0 && shadow_tile_size(*shadow) > ROVER_BALANCED_SHADOW_TILE_PX) {
        shadow->size_px = ROVER_BALANCED_SHADOW_TILE_PX;
    }
}

static rover_status_t rover_apply_daylight(const demo_t *demo, daylight_t *out,
                                           render_pass_t *pass)
{
    assert(demo && out && pass && !pass->daylight);
    if (!demo->daylight_active) {
        if (demo->metal || (pass->planar && pass->hybrid_reflections)) {
            pass->reflection_probe = &demo->sky;
            pass->env.reflection_strength = ROVER_FINISH_REFLECTION;
        }
        return ROVER_OK;
    }
    daylight_status_t status = daylight_sample(&ROVER_DAY, out, demo->sky_hour);
    if (status != DAYLIGHT_OK)
        return rover_report(ROVER_ERR_DRAW, "sky", (int)status);
    /* F7 scales the selected sky and its authored sun together. */
    out->colors.intensity *= pass->env.sky_intensity;
    pass->daylight = out;
    return ROVER_OK;
}

static rover_status_t rover_prepare_bloom(rover_t *rover, render_pass_t *pass,
                                           render_stage_t *stage)
{
    assert(rover != NULL && pass != NULL && stage != NULL);
    if (rover->demo.bloom == DEMO_BLOOM_OFF)
        return ROVER_OK;
    pass->env.bloom_strength = ROVER_BLOOM_STRENGTH;
    if (rover->demo.bloom == DEMO_BLOOM_ON)
        return ROVER_OK;
    pass->measure_stages = rover->demo.bloom == DEMO_BLOOM_PROFILE;
    if (!render_post_is_live(&rover->vignette)) {
        render_status_t status = render_post_init(&rover->vignette, ROVER_VIGNETTE);
        if (status != RENDER_OK)
            return rover_report(ROVER_ERR_DRAW, "vignette shader", (int)status);
    }
    *stage = (render_stage_t){
        .program = &rover->vignette, .input = RENDER_PREVIOUS, .divisor = 1
    };
    pass->stages = stage;
    pass->stage_count = 1;
    /* FXAA finishes reading the unfiltered display before the vignette writes. */
    pass->reuse_stage_targets = pass->post != NULL && pass->fxaa;
    return ROVER_OK;
}

static const char *rover_select_bloom_label(const rover_t *rover)
{
    assert(rover != NULL);
    if (rover->demo.bloom == DEMO_BLOOM_OFF)
        return NULL;
    bool lens = rover->demo.bloom != DEMO_BLOOM_ON;
    if (!rover->renderer.stats.bloom_active)
        return lens ? "LENS" : "BLOOM - N/A";
    return lens ? "BLOOM / LENS" : "BLOOM";
}

static const char *rover_select_filter_label(const rover_t *rover)
{
    assert(rover != NULL);
    demo_filter_preset_t filter = demo_select_filter(rover->demo.filter);
    if (filter.samples && !rover->renderer.scene_samples)
        return filter.unavailable;
    if (filter.anisotropy > 1 && !rover->demo.anisotropic)
        return filter.unavailable;
    return filter.label;
}

static mesh_stream_frame_t rover_step_pages(rover_t *rover, const render_pass_t *pass)
{
    assert(rover && rover->pages && pass);
    mesh_lookahead_t motion = {.horizon_s = ROVER_LOOKAHEAD_S, .upload_bytes = ROVER_PAGE_BYTES};
    if (rover->predict_lod && !rover->lookahead && !rover->pause.open &&
        demo_is_chasing(&rover->demo) &&
        physics_velocity(&rover->physics, &motion.velocity_mps, rover->demo.player.body) ==
            PHYSICS_OK)
        return mesh_stream_step_ahead(rover->pages, &rover->renderer, pass, motion);
    return mesh_stream_step(rover->pages, &rover->renderer, pass->scene, ROVER_PAGE_BYTES);
}

static rover_status_t rover_open_pages(rover_t *rover)
{
    assert(rover && rover->stream_lod);
    if (rover->pages)
        return ROVER_OK;
#ifdef __EMSCRIPTEN__
    const char *root = ROVER_ASSET_DIR;
#else
    const char *root = rover->asset_root;
#endif
    char fine[PATH_BYTES];
    char trim[PATH_BYTES];
    if (path_join(fine, sizeof(fine), root, "meshes/crate-fine.obj") != PATH_OK ||
        path_join(trim, sizeof(trim), root, "meshes/crate-trim.obj") != PATH_OK)
        return ROVER_ERR_DRAW;
    const mesh_source_t files[] = {{.path = fine}, {.path = trim}};
    mesh_status_t result = mesh_stream_create(&rover->pages, files, ROVER_LOD_BOX,
                                               ROVER_RESIDENT_BYTES);
    if (result != MESH_OK)
        return rover_report(ROVER_ERR_DRAW, "crate stream", (int)result);
    rover->crate_detail = (scene_detail_t){
        .max_distance_m = ROVER_CULL_M, .min_radius_px = ROVER_CULL_PX,
        .finest = rover->lean_lod ? ROVER_LOD_TRIM : ROVER_LOD_FINE,
        .cache = mesh_stream_cache(rover->pages), .radius_m = 1, .max_error_px = 3,
        .count = ROVER_LOD_BOX,
        .levels = {{.slot = ROVER_LOD_FINE, .error_m = 0.03f},
                   {.slot = ROVER_LOD_TRIM, .error_m = 0.09f}}
    };
    return ROVER_OK;
}

static rover_status_t rover_crate_detail(rover_t *rover)
{
    assert(rover && rover->demo.show_queue);
    demo_t *demo = &rover->demo;
    demo_status_t loaded = demo_load_detail(demo, !rover->lean_lod, rover->stream_lod);
    if (loaded != DEMO_OK)
        return rover_report(ROVER_ERR_DRAW, "crate detail", (int)loaded);
    if (ROVER_STREAM_ENABLED && rover->stream_lod)
        return rover_open_pages(rover);
    float trim_px = rover->lean_lod ? ROVER_LEAN_PX : ROVER_TRIM_PX;
    rover->crate_detail = (scene_detail_t){
        .max_distance_m = ROVER_CULL_M, .min_radius_px = ROVER_CULL_PX,
        .finest = rover->lean_lod || !mesh_is_live(demo->crate_fine) ? 1 : 0,
        .count = ROVER_LOD_BOX,
        .levels = {{.mesh = demo->crate_trim, .below_px = ROVER_FINE_PX},
                   {.mesh = demo->crate_mesh, .below_px = trim_px}}
    };
    return ROVER_OK;
}

static rover_status_t rover_queue_preview(rover_t *rover)
{
    assert(rover && rover->demo.show_queue);
    demo_t *demo = &rover->demo;
    scene_t *scene = &rover->presentation;
    ROVER_TRY(rover_crate_detail(rover));
    for (size_t i = 0; i < demo->course.prop_count; ++i) {
        const course_prop_t *prop = &demo->course.props[i];
        if (!prop->dynamic && prop->skin == COURSE_SKIN_CRATE)
            ROVER_TRY(rover_set_crate(rover, demo->props[i].node));
    }
    if (demo->course.push_prop >= demo->course.prop_count)
        return ROVER_OK;
    size_t target = demo->props[demo->course.push_prop].node;
    if (target >= scene->count)
        return ROVER_ERR_DRAW;
    scene_material_t ghost = scene->nodes[target].material;
    ghost.blend = SCENE_BLENDED;
    ghost.opacity = ROVER_CRATE_OPACITY;
    scene_status_t result = scene_set_material(scene, target, ghost);
    return result == SCENE_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t rover_set_crate(rover_t *rover, size_t node)
{
    assert(rover && rover->demo.show_queue);
    scene_t *scene = &rover->presentation;
    if (node >= scene->count || !scene->nodes[node].occupied)
        return ROVER_ERR_DRAW;
    if (!scene->nodes[node].visible)
        return ROVER_OK;
    const demo_t *demo = &rover->demo;
    mesh_t base = rover->crate_detail.finest ? demo->crate_trim : demo->crate_fine;
    if (rover->stream_lod)
        base = demo->crate_mesh;
    scene_material_t slats = scene->nodes[node].material;
    slats.blend = SCENE_CUTOUT;
    slats.cutoff = ROVER_SLAT_CUTOFF;
    scene_status_t status = scene_set_drawable(scene, node, base, demo->crate_slats);
    if (status == SCENE_OK)
        status = scene_set_material(scene, node, slats);
    if (status == SCENE_OK)
        status = scene_set_detail(scene, node, &rover->crate_detail);
    return status == SCENE_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static void rover_count_crates(const rover_t *rover, size_t *counts)
{
    assert(rover && rover->demo.show_queue);
    assert(counts);
    const draw_queue_t *queue = &rover->renderer.queue;
    const scene_t *scene = &rover->presentation;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->visible || scene->nodes[entry->node].detail != &rover->crate_detail)
            continue;
        size_t level = queue->history[entry->node].level;
        assert(level <= ROVER_LOD_BOX);
        ++counts[level];
    }
}

static rover_status_t rover_counter_label(const rover_t *rover, char *out, size_t capacity)
{
    assert(rover && (rover->demo.show_queue || rover->demo.show_grass));
    assert(out && capacity);
    const perf_render_t *stats = &rover->renderer.stats;
    int length = 0;
    if (rover->demo.show_queue) {
        const char *preset = rover->lean_lod ? "LEAN" : "FULL";
        if (rover->stream_lod)
            preset = rover->lean_lod ? "STREAM-LEAN" : "STREAM";
        size_t counts[ROVER_LOD_BOX + 1] = {0};
        rover_count_crates(rover, counts);
        length = snprintf(out, capacity, "%s DRAWS %" PRIu64 " BINDS %" PRIu64 " LOD %zu/%zu/%zu",
                          preset, stats->draw_calls, stats->texture_binds, counts[ROVER_LOD_FINE],
                          counts[ROVER_LOD_TRIM], counts[ROVER_LOD_BOX]);
    } else {
        length = snprintf(out, capacity, "INSTANCES %" PRIu64 " CELLS %" PRIu64,
                          stats->instances_drawn, stats->cells_visible);
    }
    return rover_is_complete_line(length, capacity) ? ROVER_OK : ROVER_ERR_DRAW;
}

static const char *rover_hud_label(const rover_t *rover, hud_rect_t *panel, const char *mode)
{
    assert(rover && panel);
    static const char *const shadows[DEMO_SHADOW_COUNT] = {
        "SHADOWS - FIXED", "SHADOWS - FITTED", "SHADOWS - TINT"
    };
    if (rover->demo.shadow_notice_s > 0) {
        panel->width = ROVER_NOTICE_WIDTH;
        if (rover->demo.cascade_notice)
            return shadows[rover->demo.shadow_mode];
        return rover->demo.filtered_shadows ? "SHADOWS - FILTERED" : "SHADOWS - NEAREST";
    }
    if (mode != NULL)
        return mode;
    if (rover->show_impacts) {
        panel->width = ROVER_NOTICE_WIDTH;
        return rover->impact_notice_s > 0 ? rover->impact_label : "IMPACT - READY";
    }
    return demo_is_chasing(&rover->demo) ? "CAMERA - CHASE" : "CAMERA - FREE";
}

static rover_status_t rover_preview_label(const rover_t *rover, char *out, size_t capacity)
{
    assert(rover && (rover->demo.show_queue || rover->demo.show_grass ||
                     rover->demo.daylight_active));
    assert(out && capacity > 0 && out[0] == '\0');
    if (rover->demo.show_queue || rover->demo.show_grass)
        ROVER_TRY(rover_counter_label(rover, out, capacity));
    if (!rover->demo.daylight_active)
        return ROVER_OK;
    size_t used = strlen(out);
    size_t remaining = capacity - used;
    int length = snprintf(out + used, remaining, "%sSKY - %02d H", used ? " " : "",
                          (int)rover->demo.sky_hour);
    return rover_is_complete_line(length, remaining) ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t rover_draw_hud(rover_t *rover, hud_view_t view)
{
    assert(rover != NULL);
    if (rover->pause.open)
        return rover_pause_draw(rover, view);
    if (!rover->convoy)
        ROVER_TRY(rover_draw_prompt(rover, view));
    ROVER_TRY(rover_draw_mode(rover, view));
    if (rover->show_impacts)
        ROVER_TRY(rover_draw_probes(rover, view));
    return rover_draw_effects(rover, view);
}

static rover_status_t rover_draw_mode(rover_t *rover, hud_view_t view)
{
    assert(rover && !rover->pause.open);
    hud_rect_t panel = {
        .x = ROVER_PANEL_MARGIN_PX, .y = ROVER_PANEL_MARGIN_PX,
        .width = ROVER_PANEL_WIDTH_PX, .height = ROVER_PANEL_HEIGHT_PX
    };
    char counters[ROVER_COUNTER_BYTES + ROVER_CLOCK_BYTES] = {0};
    const char *mode = windsock_label(&rover->demo.windsock);
    const demo_t *demo = &rover->demo;
    bool preview = demo->show_queue || demo->show_grass || demo->daylight_active;
    if (preview && !mode && rover->impact_notice_s <= 0 && demo->shadow_notice_s <= 0) {
        ROVER_TRY(rover_preview_label(rover, counters, sizeof(counters)));
        panel.width = (float)(strlen(counters) * HUD_ADVANCE * ROVER_LABEL_SCALE
                              + ROVER_LABEL_PADDING_PX);
        mode = counters;
    }
    mode = rover_hud_label(rover, &panel, mode);
    return rover_draw_notice(rover, view, panel, mode);
}

static hud_text_style_t rover_label_style(hud_rect_t panel)
{
    assert(panel.width > 0 && panel.height > 0);
    return (hud_text_style_t) {
        .x = panel.x + (float)ROVER_LABEL_INSET_X_PX,
        .y = panel.y + (float)ROVER_LABEL_INSET_Y_PX,
        .pixel_size = ROVER_LABEL_SCALE, .color = {.x = 1, .y = 1, .z = 1}
    };
}

static rover_status_t rover_draw_notice(rover_t *rover, hud_view_t view, hud_rect_t panel,
                                        const char *text)
{
    assert(rover != NULL && text != NULL);
    assert(panel.width > 0 && panel.height > 0);
    render_status_t status = render_draw_hud_rect(&rover->renderer, view, panel,
                                                   ROVER_HUD_BACKGROUND);
    if (status != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "HUD panel", (int)status);
    return rover_draw_label(&rover->renderer, view, text, rover_label_style(panel));
}

static rover_status_t rover_draw_effects(rover_t *rover, hud_view_t view)
{
    assert(rover != NULL && rover->demo.output < DEMO_OUTPUT_COUNT);
    const demo_t *demo = &rover->demo;
    const char *effects[] = {
        demo_preset(demo->output).label, rover_select_bloom_label(rover),
        rover_select_filter_label(rover), demo->metal ? "METAL" : NULL,
        demo->lights ? "LIGHTS" : NULL
    };
    size_t count = sizeof(effects) / sizeof(effects[0]);
    size_t lines = 0;
    for (size_t i = 0; i < count; i++)
        lines += effects[i] != NULL;
    if (!lines)
        return ROVER_OK;
    float offset = 0;
    if (rover->convoy)
        offset = ROVER_CONVOY_OFFSET_PX;
    else if (rover->show_impacts)
        offset = ROVER_PROBES_HEIGHT_PX + ROVER_PANEL_GAP_PX;
    hud_rect_t panel = ROVER_EFFECT_PANEL;
    panel.y += offset;
    panel.height += (float)(lines - 1) * ROVER_LABEL_STEP;
    renderer_t *renderer = &rover->renderer;
    render_status_t rect = render_draw_hud_rect(renderer, view, panel, ROVER_HUD_BACKGROUND);
    if (rect != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "effect panel", (int)rect);
    hud_text_style_t row = rover_label_style(panel);
    for (size_t i = 0; i < count; i++) {
        if (effects[i] == NULL)
            continue;
        ROVER_TRY(rover_draw_label(renderer, view, effects[i], row));
        row.y += ROVER_LABEL_STEP;
    }
    if (!renderer->stats.stages_requested)
        return ROVER_OK;
    float next = panel.y + panel.height + (float)ROVER_PANEL_GAP_PX;
    return rover_draw_stage_times(rover, view, next);
}

static rover_status_t rover_draw_stage_times(rover_t *rover, hud_view_t view, float y)
{
    assert(rover != NULL && rover->renderer.stats.stages_requested);
    char text[HUD_MAX_CHARS + 1] = {0};
    perf_status_t status = perf_format_stages(text, sizeof(text), &rover->renderer.stats);
    if (status != PERF_OK)
        return rover_report(ROVER_ERR_DRAW, "post times", (int)status);
    hud_rect_t panel = ROVER_TIMING_PANEL;
    panel.y = y;
    render_status_t rect = render_draw_hud_rect(&rover->renderer, view, panel, vec_zero());
    if (rect != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "post panel", (int)rect);
    hud_text_style_t style = ROVER_TIMING_ROW;
    style.y += y;
    return rover_draw_label(&rover->renderer, view, text, style);
}

static rover_status_t rover_draw_label(renderer_t *renderer, hud_view_t view,
                                       const char *text, hud_text_style_t style)
{
    assert(renderer != NULL && text != NULL);
    render_status_t status = render_draw_hud_text(renderer, view, text, style);
    if (status != RENDER_OK)
        return rover_report(ROVER_ERR_DRAW, "HUD label", (int)status);
    return ROVER_OK;
}

static rover_status_t rover_draw_probes(rover_t *rover, hud_view_t view)
{
    assert(rover && rover->show_impacts && rover->gate_event);
    rover_probe_t probe = {0};
    rover_readout_t text = {0};
    ROVER_TRY(rover_read_probe(rover, &probe));
    ROVER_TRY(rover_format_probe(&text, &probe));

    static const hud_rect_t panel = {
        .x = ROVER_PANEL_MARGIN_PX, .y = ROVER_PANEL_Y_PX,
        .width = ROVER_PROBES_WIDTH_PX, .height = ROVER_PROBES_HEIGHT_PX
    };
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

static rover_status_t rover_boot(rover_t *rover, rover_options_t options)
{
    rover->render_alpha = 1;
    ROVER_TRY(rover_boot_engine(rover));
    ROVER_TRY(rover_boot_demo(rover, options));
    if (options.interactive) {
        bool chase = demo_is_chasing(&rover->demo);
        rover_status_t status = rover_load_settings(rover, &chase);
        if (status == ROVER_OK) {
            demo_status_t applied = demo_set_chase(&rover->demo, chase);
            if (applied != DEMO_OK)
                return rover_report(ROVER_ERR_BOOT, "restore camera", (int)applied);
        } else {
            fputs("rover: settings unavailable, changes apply to this session only\n", stderr);
        }
    }
    rover->prev_ns = host_ticks_ns();
    rover->titled_chase = !demo_is_chasing(&rover->demo);
    rover_retitle(rover);
    return ROVER_OK;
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

static rover_status_t rover_boot_demo(rover_t *rover, rover_options_t options)
{
    char *assets = rover->asset_root;

    if (path_join(assets, (size_t)PATH_BYTES, host_base_path(), ROVER_ASSET_DIR) != PATH_OK)
        return rover_report(ROVER_ERR_BOOT, "asset path", 0);

    demo_host_t host = {
        .scene = &rover->scene,
        .physics = &rover->physics,
        .camera = &rover->camera,
        .planar = options.planar,
        .hybrid_reflections = options.hybrid_reflections,
        .planar_preset = options.planar_preset,
        .control = &rover->control,
        .input = &rover->input,
        .meshlets = options.meshlets,
        .truck = options.truck,
        .grain = options.grain,
        .asset_root = assets,
        .camera_motion = options.camera_motion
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

static rover_status_t rover_simulate(rover_t *rover, float frame_s)
{
    size_t steps = 0;

    if (!rover->convoy)
        ROVER_TRY(rover_update_impacts(rover, frame_s));
    if (timestep_advance(&rover->timestep, &steps, frame_s) != TIMESTEP_OK)
        return rover_report(ROVER_ERR_STEP, "timestep", 0);
    float look_s = fminf(frame_s, ROVER_FRAME_MAX_S);
    ROVER_TRY(rover_from_demo(demo_begin_frame(&rover->demo, look_s)));
    rover->render_alpha = timestep_alpha(&rover->timestep);
    for (size_t step = 0; step < steps; step++) {
        if (scene_snapshot(&rover->scene) != SCENE_OK)
            return ROVER_ERR_STEP;
        ROVER_TRY(rover_step(rover));
        const char *impact = rover_read_contacts(rover);
        if (impact != NULL) {
            ROVER_TRY(rover_hold_impact(rover, impact, steps - step - 1));
            break;
        }
    }
    return rover_from_demo(demo_finish_frame(&rover->demo, frame_s));
}

static rover_status_t rover_step(rover_t *rover)
{
    assert(rover);
    if (rover->convoy) {
        ROVER_TRY(convoy_step(rover->convoy));
    } else {
        ROVER_TRY(rover_from_demo(demo_substep(&rover->demo, ROVER_STEP_S)));
        ROVER_TRY(rover_landing_motion(rover));
    }
    pennant_status_t flag = pennant_step(&rover->demo.pennant, &rover->scene, ROVER_STEP_S);
    if (flag != PENNANT_OK)
        return rover_report(ROVER_ERR_STEP, "pennant step", (int)flag);
    return ROVER_OK;
}

static rover_status_t rover_landing_motion(rover_t *rover)
{
    assert(rover);
    if (!rover->demo.host.camera_motion || !demo_is_chasing(&rover->demo))
        return ROVER_OK;
    const physics_report_t *report = &rover->physics.report;
    for (size_t i = 0; i < report->count; ++i) {
        const physics_event_t *event = &report->events[i];
        if (!rover_is_hard_contact(event))
            continue;
        if (!nn_ref_is_none(event->b) || !rover_is_same_ref(event->a, rover->control.body))
            continue;
        camera_status_t status = camera_add_trauma(&rover->camera, 1);
        return status == CAMERA_OK ? ROVER_OK : ROVER_ERR_STEP;
    }
    return ROVER_OK;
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

static bool rover_is_hard_contact(const physics_event_t *event)
{
    assert(event);
    return event->kind == PHYSICS_CONTACT && event->approach_mps >= ROVER_IMPACT_MPS;
}

static const char *rover_impact_label(const physics_event_t *event, nn_ref_t player)
{
    assert(event && !nn_ref_is_none(player));
    if (!rover_is_hard_contact(event))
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

    if (chase == rover->titled_chase && colliders == rover->titled_colliders &&
        rover->preferences.persistent == rover->titled_persistent)
        return;
    int32_t bytes = snprintf(title, sizeof(title), "nn3d rover  %s  colliders %s  settings %s",
                             chase ? ROVER_CHASE : ROVER_FREE, colliders ? "on" : "off",
                             rover->preferences.persistent ? "persistent" : "session-only");
    if (bytes < 0 || (size_t)bytes >= sizeof(title))
        return;
    window_set_title(rover->window, title);
    rover->titled_chase = chase;
    rover->titled_colliders = colliders;
    rover->titled_persistent = rover->preferences.persistent;
}
