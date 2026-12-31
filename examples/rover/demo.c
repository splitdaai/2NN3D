/* demo.c: loads the drive scene and steps the player, props, and chase camera. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demo.h"
#include "nn3d/asset_pack.h"
#include "nn3d/color.h"
#include "nn3d/entry.h"
#include "nn3d/gltf_gpu.h"
#include "nn3d/id.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/path.h"
#include "nn3d/world.h"

enum { DEMO_PULSE_MS = 250, DEMO_STRIPE_COLORS = 2 };
enum { DEMO_PANEL_PX = 16, DEMO_PLANK_PX = 4, DEMO_ALPHA = 3, DEMO_RGBA = DEMO_ALPHA + 1 };
static const uint8_t DEMO_RIM[DEMO_RGBA] = {92, 48, 22, 255};
static const uint8_t DEMO_WOOD[DEMO_RGBA] = {186, 122, 64, 255};

static const input_curve_t DEMO_STICK = { .inner = 0.18f, .outer = 0.96f, .exponent = 1.5f };
static const control_pad_look_t DEMO_PAD_LOOK = { .yaw_rad_s = 2.5f, .pitch_rad_s = 1.5f };

enum {
    DEMO_SWITCH_EVENT = 1,
    DEMO_SWITCH_VOICES = 2,
    DEMO_SWITCH_PER_S = 20,
    DEMO_WIND_EVENT = 2,
    DEMO_FLUTTER_EVENT = 3,
    DEMO_WIND_VARIANTS = 2,
    DEMO_WIND_FADE_FRAMES = MIXER_RATE / 4
};

/* Three 512-pixel tiles share a 1024-pixel atlas, the size of the fixed map. */
enum {
    DEMO_CASCADES = 3,
    DEMO_TILE_PX = SHADOW_DEFAULT_SIZE / 2
};
static const float DEMO_SHADOW_DISTANCE_M = 50.0f;
static const float DEMO_SPLIT_BLEND = 0.6f;
static const float DEMO_SHADOW_NOTICE_S = 2.0f;
static const float DEMO_PENNANT_X_M = 2.4f;
static const float DEMO_PENNANT_Z_M = 13.5f;
static const char DEMO_TRIM_MODEL[] = "meshes/crate-trim.obj";
#ifndef NN3D_ROVER_THIN
static const char DEMO_FINE_MODEL[] = "meshes/crate-fine.obj";
#endif
static const char DEMO_MARKER_MODEL[] = "meshes/marker.glb";

/* The roof windsock's cloth and its F2 gust, which blows toward the rover's left. */
static const windsock_cfg_t DEMO_WINDSOCK = {
    .bands = DEMO_WINDSOCK_BANDS, .width_m = {0.22f, 0.17f, 0.12f},
    .length_m = 0.18f, .stretch_m = 0.09f, .flat = 0.45f,
    .full_mps = 6, .turn_min_mps = 0.15f,
    .hang_rad = 1.18f, .lift_rad = 1.04f, .climb_rad_per_mps = 0.08f,
    .filter_s = 0.045f, .turn_s = 0.06f, .fill_s = 0.12f,
    .trail = {.frequency_hz = 2.6f, .damping_ratio = 0.82f},
    .lift = {.frequency_hz = 3.2f, .damping_ratio = 0.74f},
    .stretch = {.frequency_hz = 2.4f, .damping_ratio = 0.65f},
    .gust_mps = {.x = -5}, .gust_s = 2.4f
};
static const demo_filter_preset_t DEMO_FILTERS[DEMO_FILTER_COUNT] = {
    [DEMO_FILTER_OFF] = {0},
    [DEMO_FILTER_MSAA] = {
        .samples = RENDER_MSAA_4X, .label = "MSAA", .unavailable = "MSAA - N/A"
    },
    [DEMO_FILTER_FXAA] = {.fxaa = true, .label = "FXAA"},
    [DEMO_FILTER_TERRAIN] = {
        .anisotropy = 8, .label = "ANISO", .unavailable = "ANISO - N/A"
    }
};

static const float DEMO_NOON_H = 12;
static const float DEMO_DAY_H = 24;
static const float DEMO_HOURS_PER_S = 0.5f;
static const float DEMO_SWITCH_GAIN = 0.25f;
static const float DEMO_SWITCH_GAIN_MAX = 0.4f;
static const float DEMO_SWITCH_PITCH_MIN = 1.2f;
static const float DEMO_SWITCH_PITCH_MAX = 1.4f;
static const float DEMO_AUDIO_RANGE_M = 24.0f;
static const float DEMO_FLUTTER_GAIN = 0.18f;
static const float DEMO_FLUTTER_PITCH = 1.8f;
static const float DEMO_WIND_GAIN = 0.3f;
static const float DEMO_WIND_PITCH_MIN = 0.85f;
static const float DEMO_WIND_PITCH_MAX = 1.15f;
static const float DEMO_DUST_SIZE_M = 0.13f;
static const float DEMO_DUST_PERIOD_S = 0.06f;
static const float DEMO_DUST_LIFE_S = 0.65f;
static const float DEMO_DUST_GRAVITY = -2.0f;
static const float DEMO_DUST_SPEED_MIN = 0.6f;
static const float DEMO_PLAYER_RADIUS_M = 0.55f;
static const float DEMO_MAX_SPEED_MPS = 8.0f;
static const float DEMO_TERRAIN_CELL_M = 1.0f;
static const float DEMO_HEIGHT_SCALE_M = 6.0f;
static const float DEMO_FRICTION = 0.45f;
static const float DEMO_PUSH_RESTITUTION = 0.05f;
static const float DEMO_UNIT_MASS = 1.0f;
static const vec3_t DEMO_MAST_TIP = { .x = -0.29f, .y = 1.14f, .z = 0.32f };
static const float DEMO_ROOF_Y = 0.25f;
static const float DEMO_MAST_WIDTH_M = 0.045f;
static const float DEMO_HALF = 0.5f;
static const vec3_t DEMO_TRUCK_MAST_TIP = { .x = -0.5f, .y = 1.93f, .z = 0 };
static const float DEMO_TRUCK_ROOF_Y = 0.97f;
static const vec3_t DEMO_TRUCK_HALF_M = {1.1f, 0.8f, 2.65f};
/* Leave space for the steering wheels at the edge of the 64 m practice field. */
static const physics_bounds_t DEMO_TRUCK_BOUNDS = {
    .min_x = -30, .max_x = 30, .min_z = -30, .max_z = 30
};
static const float DEMO_TRUCK_PITCH_LIMIT_RAD = 0.45f;
static const float DEMO_TRUCK_ROLL_LIMIT_RAD = 0.35f;
static const float DEMO_TIRE_RADIUS_M = 0.44f;
static const float DEMO_TRAVEL_M = 0.28f;
static const struct {
    const char *name;
    bool steers;
} DEMO_WHEELS[] = {{"FL", true}, {"FR", true}, {"RL", false}, {"RR", false}};
/* Display tints (3.8, .85, .18) and (3.1, 3.2, 3.4), decoded once with the sRGB
 * power curve ((c + .055) / 1.055)^2.4 extended above one for material gains. */
static const vec3_t DEMO_STRIPES[DEMO_STRIPE_COLORS] = {
    {.x = 22.420878f, .y = 0.692071f, .z = 0.027212f},
    {.x = 13.860936f, .y = 14.938826f, .z = 17.237307f}
};
/* Linear fog lifts dark blue faster. Keep the orange cloth saturated at chase distance. */
static const float DEMO_CLOTH_FOG_PER_M = 0.0014f;

/* The final pair isolates highlight clipping by changing only the scene target. */
static const demo_preset_t DEMO_PRESETS[DEMO_OUTPUT_COUNT] = {
    [DEMO_OUTPUT_NEUTRAL] = {
        .label = NULL, .exposure = 1, .tone = RENDER_TONE_NONE, .light_scale = 1
    },
    [DEMO_OUTPUT_DOUBLE] = {
        .label = "NONE - 2X", .exposure = 2, .tone = RENDER_TONE_NONE, .light_scale = 1
    },
    [DEMO_OUTPUT_ACES] = {
        .label = "ACES - 2X", .exposure = 2, .tone = RENDER_TONE_ACES, .light_scale = 1
    },
    [DEMO_OUTPUT_AGX] = {
        .label = "AGX - 2X", .exposure = 2, .tone = RENDER_TONE_AGX, .light_scale = 1
    },
    [DEMO_OUTPUT_BRIGHT] = {
        .label = "AUTO LIGHT 4X", .exposure = 1, .tone = RENDER_TONE_ACES, .light_scale = 4
    },
    [DEMO_OUTPUT_RGBA8] = {
        .label = "RGBA8 LIGHT 4X", .exposure = 1, .tone = RENDER_TONE_ACES, .light_scale = 4,
        .force_rgba8 = true
    }
};

static const camera_cfg_t DEMO_CAMERA = {
    .lens = { .fov_y_rad = 1.0f, .near_m = 0.1f, .far_m = 250.0f },
    .chase = {
        .distance_m = 6.5f,
        .height_m = 1.8f,
        .look_height_m = 0.9f,
        .boom_min_rad = 0.15f,
        .boom_max_rad = 1.15f,
        .clearance_m = 0.12f,
        .min_length_m = 0.65f,
        .terrain_samples = 128,
        .extension_s = 0.4f,
        .boom_per_px = 0.004f
    }
};

static const camera_motion_cfg_t DEMO_MOTION = {
    .motion_scale = 1, .decay_s = 0.5f, .shake_hz = 9, .shake_rad = 0.025f,
    .shake_m = 0.05f, .seed = 23,
    .lead_s = 0.18f, .lead_max_m = 1.2f, .lead_hz = 2, .follow_hz = 2.5f,
    .speed_fov_rad = 0.15f, .fov_half_life_s = 0.2f
};

static const camera_chase_t DEMO_TRUCK_CAMERA = {
    .distance_m = 8, .height_m = 2.3f, .look_height_m = 0.7f,
    .boom_min_rad = 0.15f, .boom_max_rad = 1.15f, .boom_per_px = 0.004f,
    .clearance_m = 0.12f, .min_length_m = 0.65f, .terrain_samples = 128, .extension_s = 0.4f,
    .yaw_per_px = 0.003f, .recentre_rad_s = 1.6f, .recentre_min_mps = 0.5f
};

static const control_vehicle_cfg_t DEMO_TRUCK_DRIVE = {
    .actions = {.throttle = DEMO_ACTION_FORWARD, .steer = DEMO_ACTION_STRAFE,
                .brake = DEMO_ACTION_BRAKE, .parking_brake = DEMO_ACTION_JUMP},
    .steer_positive_right = true,
    .wheelbase_m = 3.6f, .accel_mps2 = 6, .brake_mps2 = 12, .parking_brake_mps2 = 18,
    .drag_mps2 = 1.5f, .max_speed_mps = 13, .reverse_mps = 5,
    .steer_limit_rad = 0.55f, .steer_rate_rad_s = 1.8f
};

static const control_actions_t DEMO_CONTROL_ACTIONS = {
    .forward = DEMO_ACTION_FORWARD,
    .strafe = DEMO_ACTION_STRAFE,
    .rise = DEMO_ACTION_RISE,
    .look_x = DEMO_ACTION_LOOK_X,
    .look_y = DEMO_ACTION_LOOK_Y,
    .jump = DEMO_ACTION_JUMP
};

static const control_tuning_t DEMO_CONTROL_TUNING = {
    .accel_mps2 = 28.0f,
    .jump_mps = 6.5f,
    .fly_mps = 8.0f,
    .yaw_per_px = 0.003f,
    .pitch_per_px = 0.003f,
    .pitch_limit_rad = 1.2f,
    .max_speed_mps = 7.5f,
    .friction = 6.0f,
    .stop_speed_mps = 2.0f,
    .air_max_speed_mps = 7.5f,
    .air_accel_mps2 = 7.0f,
    .air_friction = 0.4f,
    .air_stop_speed_mps = 1.0f,
    .slope_limit_rad = 0.8f,
    .snap_m = 0.12f,
    .step_height_m = 0.25f,
    .coyote_steps = 5,
    .jump_buffer_steps = 6,
    .jump_cut = 0.55f,
    .rise_gravity = 1.1f,
    .fall_gravity = 1.7f,
    .apex_gravity = 0.5f,
    .apex_speed_mps = 1.0f
};

static const scene_material_t DEMO_OUTDOOR = { .tint = {1, 1, 1}, .fog_per_m = 0.008f };

static const float DEMO_LAMP_STRENGTH = 2;

static const render_env_t DEMO_ENV = {
    /* RGB of the generated sky horizon, expressed as normalized texture samples. */
    .fog_color = { 0.77647f, 0.85882f, 0.95294f },
    .clear_color = { 0.53f, 0.70f, 0.90f },
    .shadow = { .center = {0, 0, 8}, .radius_m = 32, .bias = 0.002f, .strength = 0.75f },
    .light_dir = { 0.35f, -1.0f, 0.20f }, /* Opposite sun in tools/gen_assets.py. */
    .ambient = 0.38f,
    .sun_color = {.x = 1, .y = 1, .z = 1}, .sky_intensity = 1,
    .line_color = { 0.15f, 0.95f, 0.30f }
};

static const char *const DEMO_SKY_TAILS[TEXTURE_CUBE_FACES] = {
    "textures/sky_pos_x.bmp",
    "textures/sky_neg_x.bmp",
    "textures/sky_pos_y.bmp",
    "textures/sky_neg_y.bmp",
    "textures/sky_pos_z.bmp",
    "textures/sky_neg_z.bmp"
};

/* How one spawned node is drawn. */
typedef struct {
    vec3_t scale;
    mesh_t mesh;
    texture_t texture;
} demo_look_t;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define DEMO_TRY(expr)                      \
    do {                                    \
        demo_status_t demo_try_s_ = (expr); \
        if (demo_try_s_ != DEMO_OK)         \
            return demo_try_s_;             \
    } while (0)

/* Preallocates the drawables that demo_reset_dust hides before the first frame. */
static demo_status_t demo_init_dust(demo_t *demo);

/* Emits behind a moving rover. */
static demo_status_t demo_emit_dust(demo_t *demo, vec3_t velocity, float dt_s);

/* Copies active particles to their scene drawables. */
static demo_status_t demo_sync_dust(demo_t *demo);

/* Clears the emitter and hides all pooled drawables at the restored spawn. */
static demo_status_t demo_reset_dust(demo_t *demo);

/* Maps particle argument and capacity errors into the game status domain. */
static demo_status_t demo_from_particle(particle_status_t status);

/* Convert display-authored colours to the neutral lighting used by every preset. */
static render_env_t demo_linear_env(void);

/* Scale every light equally before applying the selected display settings. Pure. */
static render_env_t demo_apply_preset(render_env_t env, demo_output_t output);

/* Rejects a host with a NULL pointer. Fails with DEMO_ERR_ARG. */
static demo_status_t demo_validate_host(demo_host_t host);

/* Initializes the borrowed camera and controller with the demo tuning. */
static demo_status_t demo_init_rig(demo_t *demo);

/* Loads every demo asset. Loaded assets stay in demo for demo_deinit. */
static demo_status_t demo_load(demo_t *demo);

/* Decode one relative WAV into a slot owned by the live demo. Propagate path/file errors. */
static demo_status_t demo_load_sound(const demo_t *demo, audio_sound_t **out, const char *tail);

/* Joins the asset root and a tail. Fails with DEMO_ERR_LIMIT. */
static demo_status_t demo_path(const demo_t *demo, char *buf, const char *tail);

/* Fill an empty CPU slot once. Borrow all inputs. Path or parse errors leave it empty. */
static demo_status_t demo_read_mesh(const demo_t *demo, mesh_cpu_t *cpu, const char *tail);

/* Upload one OBJ from the borrowed demo. Consume an optional staged copy even on GPU error. */
static demo_status_t demo_load_mesh(const demo_t *demo, mesh_t *mesh, mesh_cpu_t *staged,
                                    const char *tail);

/* Uploads one image into texture. */
static demo_status_t demo_load_texture(const demo_t *demo, texture_t *texture, const char *tail,
                                       texture_space_t space);

/* Select a supplied rock texture with the original BMP as the portable fallback. */
static demo_status_t demo_load_rock(demo_t *demo);

/* Load the rover finish into the borrowed demo. demo_deinit releases partial uploads. */
static demo_status_t demo_load_finish(demo_t *demo);

/* Upload a cutout texture with gaps between boards. The caller owns the GPU handle. */
static demo_status_t demo_upload_slats(texture_t *out);

/* Load the marker and its GPU meshes once for all course rebuilds. */
static demo_status_t demo_load_marker(demo_t *demo);

/* Load the optional truck before creating its wheel rig. */
static demo_status_t demo_load_truck(demo_t *demo);

/* Upload a parsed model and report either failure against the same asset path. */
static demo_status_t demo_finish_model(gltf_gpu_t **gpu, gltf_asset_t *asset,
                                       gltf_status_t status, const char *path);

/* Loads the heightfield, its colour, and its mesh. */
static demo_status_t demo_load_terrain(demo_t *demo);

/* Load the generated terrain colour from its own asset shard. */
static demo_status_t demo_load_terrain_color(const demo_t *demo, texture_t *texture);

/* Loads the six sky faces. */
static demo_status_t demo_load_sky(demo_t *demo);

/* Spawns the world after assets are loaded. */
static demo_status_t demo_build(demo_t *demo);

/* Use the top face of the unit crate mesh as the local reflection plane. */
static demo_status_t demo_add_panel(demo_t *demo);

/* Spawns the terrain node at the origin. */
static demo_status_t demo_add_terrain(demo_t *demo);

/* Appends the static trail marker from the game-authored world manifest. */
static demo_status_t demo_add_marker(demo_t *demo);
/* Borrows the marker assets for world placement. */
static world_model_t demo_resolve_marker(void *user, const char *relative_path);

/* Spawns one crate-mesh body from the prop table. */
static demo_status_t demo_add_prop(demo_t *demo, demo_slot_t *slot, course_prop_t prop);

/* Spawns the selected vehicle on its own physics root. */
static demo_status_t demo_add_player(demo_t *demo);

/* Bind the truck's named body and wheel pivots under the live player root. */
static demo_status_t demo_add_truck(demo_t *demo);

/* Drive the wheel rig with actual travel from the anchor's pre-physics position. */
static demo_status_t demo_sync_wheels(demo_t *demo, vec3_t before);

/* Adds the roof mast to a live demo. Propagates scene allocation or setup failures. */
static demo_status_t demo_add_mast(demo_t *demo, size_t roof);

/* Attaches the striped cloth to the rover frame. Propagates scene setup failures. */
static demo_status_t demo_add_windsock(demo_t *demo, size_t roof);

/* Advances the windsock on a live demo. Propagates scene lookup or write failures. */
static demo_status_t demo_step_windsock(demo_t *demo, vec3_t velocity, float dt_s);

/* Applies the cloth pose to a live demo. Returns DEMO_ERR_SCENE on a failed write. */
static demo_status_t demo_sync_windsock(demo_t *demo);

/* Appends a node under parent with a scale and a drawable. */
static demo_status_t demo_add_drawn(demo_t *demo, size_t *out_node, size_t parent,
                                    demo_look_t look);

/* Texture for a prop skin. */
static texture_t course_skin_texture(const demo_t *demo, course_skin_t skin);

/* World position on the ground at x, z with the bottom lifted by lift_m. */
static vec3_t demo_rest(const demo_t *demo, float x_m, float z_m, float lift_m);

/* Consumes the live demo's frame edges in order. Propagates the first action failure. */
static demo_status_t demo_apply_edges(demo_t *demo);

/* Report requested controller checks using the borrowed frame snapshot. */
static void demo_pad_feedback(const input_t *in, float frame_s);

/* On F9 update the terrain sampler only when entering or leaving its preview.
 * The loaded terrain must be live. An invalid texture leaves the preset unchanged. */
static demo_status_t demo_cycle_filter(demo_t *demo);

/* Update shadow previews from this frame's input. A cascade notice takes precedence. */
static void demo_apply_shadow_edges(demo_t *demo, const input_t *in);

/* Toggle the trail flag on demand. Ignore a full scene but propagate path, IO or scene errors. */
static demo_status_t demo_apply_pennant_edge(demo_t *demo, const input_t *in);

/* Toggle visibility flags after the pennant action succeeds. */
static void demo_apply_visibility_edges(demo_t *demo, const input_t *in);

/* Layer a positional cue in the live scene. Propagate scene or invalid audio errors. */
static demo_status_t demo_switch_cue(const demo_t *demo);

/* Build the positional layer from a borrowed camera clip at the vehicle's current pose. */
static mixer_request_t demo_switch_request(mixer_clip_t clip, mixer_source_t source);

/* Sample a vehicle node relative to the live camera into required caller storage.
 * The borrowed demo is required. Propagate scene, physics or listener errors. */
static demo_status_t demo_audio_source(const demo_t *demo, mixer_source_t *source, size_t node);

/* Estimate the live camera velocity before switching from chase or free flight. */
static vec3_t demo_listener_velocity(const demo_t *demo, mat4_t camera, vec3_t vehicle_mps);

/* Crossfade two looping previews on the borrowed demo. Invalid requests fail the frame. */
static demo_status_t demo_wind_cue(demo_t *demo);

/* Start or move the roof loop on the required demo. Propagate pose or audio input errors. */
static demo_status_t demo_follow_cloth(demo_t *demo);

/* Stop the required demo's cloth preview on reset. An expired handle is already silent. */
static demo_status_t demo_stop_flutter(demo_t *demo);

/* Drive the ambience bus from the live windsock. Ignore unavailable playback. */
static demo_status_t demo_wind_volume(demo_t *demo);

/* Keep camera controls available while playback is unavailable or the queue is full. */
static demo_status_t demo_playback_status(audio_status_t status);

/* Parents the camera to the player and binds driving input to the rover. */
static demo_status_t demo_to_chase(demo_t *demo);

/* Detaches the camera and binds driving input to it. */
static demo_status_t demo_to_free(demo_t *demo);

/* Writes a slot back to its spawn with zero velocity. */
static demo_status_t demo_still(demo_t *demo, const demo_slot_t *slot);

/* Maps a scene status onto DEMO_ERR_SCENE. */
static demo_status_t demo_from_scene(scene_status_t status);

/* Maps a clip or playback failure into the game status domain. */
static demo_status_t demo_from_audio(audio_status_t status);

/* Maps a physics status onto DEMO_ERR_PHYSICS. */
static demo_status_t demo_from_physics(physics_status_t status);

/* Maps a camera status onto DEMO_ERR_CAMERA. */
static demo_status_t demo_from_camera(camera_status_t status);

/* Maps a control status onto a demo status. */
static demo_status_t demo_from_control(control_status_t status);

demo_preset_t demo_preset(demo_output_t output)
{
    if ((size_t)output >= DEMO_OUTPUT_COUNT)
        return DEMO_PRESETS[DEMO_OUTPUT_NEUTRAL];
    return DEMO_PRESETS[output];
}

render_env_t demo_env(const demo_t *demo)
{
    if (demo == NULL)
        return demo_apply_preset(demo_linear_env(), DEMO_OUTPUT_NEUTRAL);
    render_env_t env = demo->linear_env;
    env.shadow.filtered = demo->filtered_shadows;
    if (demo->shadow_mode != DEMO_SHADOW_FIXED) {
        env.shadow.cascades = DEMO_CASCADES;
        env.shadow.size_px = DEMO_TILE_PX;
        env.shadow.distance_m = DEMO_SHADOW_DISTANCE_M;
        env.shadow.split_blend = DEMO_SPLIT_BLEND;
        env.shadow.debug_cascades = demo->shadow_mode == DEMO_SHADOW_TINT;
    }
    return demo_apply_preset(env, demo->output);
}

demo_filter_preset_t demo_select_filter(demo_filter_t mode)
{
    if ((size_t)mode >= DEMO_FILTER_COUNT)
        return DEMO_FILTERS[DEMO_FILTER_OFF];
    return DEMO_FILTERS[mode];
}

demo_status_t demo_init(demo_t *demo, demo_host_t host)
{
    if (demo == NULL)
        return DEMO_ERR_ARG;
    DEMO_TRY(demo_validate_host(host));
    memset(demo, 0, sizeof(*demo));
    demo->host = host;
    demo->metal = host.truck;
    demo->linear_env = demo_linear_env();

    char path[PATH_BYTES] = {0};
    path_status_t joined = path_join(path, sizeof(path), host.asset_root, "course.txt");
    if (joined != PATH_OK)
        return DEMO_ERR_LIMIT;
    size_t line = 0;
    course_status_t course_status = course_load(&demo->course, &line, path);
    if (course_status != COURSE_OK) {
        fprintf(stderr, "%s:%zu: %s\n", path, line, course_message(course_status));
        return DEMO_ERR_IO;
    }
    input_map_t map = { .axes = demo->course.axes, .axis_count = demo->course.axis_count,
                        .edges = demo->course.edges, .edge_count = demo->course.edge_count,
                        .left_stick = DEMO_STICK, .right_stick = DEMO_STICK };
    if (input_init(host.input, map) != INPUT_OK)
        return DEMO_ERR_ARG;
    demo_status_t status = demo_init_rig(demo);
    if (status == DEMO_OK)
        status = demo_load(demo);
    if (status == DEMO_OK)
        status = demo_build(demo);
    if (status != DEMO_OK)
        demo_deinit(demo);
    return status;
}

void demo_deinit(demo_t *demo)
{
    if (demo == NULL)
        return;
    audio_sound_destroy(demo->switch_sound);
    demo->switch_sound = NULL;
    pennant_deinit(&demo->pennant);
    audio_sound_destroy(demo->breeze);
    demo->breeze = NULL;
    audio_sound_destroy(demo->gust);
    demo->gust = NULL;
    gltf_gpu_destroy(demo->marker_gpu);
    demo->marker_gpu = NULL;
    gltf_asset_destroy(demo->marker);
    demo->marker = NULL;
    gltf_gpu_destroy(demo->truck_gpu);
    demo->truck_gpu = NULL;
    gltf_asset_destroy(demo->truck);
    demo->truck = NULL;
    mesh_deinit(&demo->rover_mesh);
    mesh_cpu_deinit(&demo->staged_fine);
    mesh_cpu_deinit(&demo->staged_trim);
    mesh_deinit(&demo->crate_fine);
    mesh_deinit(&demo->crate_trim);
    mesh_deinit(&demo->crate_mesh);
    mesh_deinit(&demo->terrain_mesh);
    texture_deinit(&demo->metal_finish.emissive_map);
    texture_deinit(&demo->metal_finish.normal_map);
    texture_deinit(&demo->metal_finish.metallic_roughness);
    texture_deinit(&demo->rover_tex);
    texture_deinit(&demo->crate_tex);
    texture_deinit(&demo->crate_slats);
    texture_deinit(&demo->rock_tex);
    texture_deinit(&demo->terrain_tex);
    skybox_deinit(&demo->sky);
    terrain_deinit(&demo->terrain);
}

demo_status_t demo_stage_detail(demo_t *demo, bool fine)
{
    if (!demo || !demo->host.asset_root || !mesh_is_live(demo->crate_mesh))
        return DEMO_ERR_ARG;
    demo_status_t status = DEMO_OK;
    if (!mesh_is_live(demo->crate_trim))
        status = demo_read_mesh(demo, &demo->staged_trim, DEMO_TRIM_MODEL);
#ifdef NN3D_ROVER_THIN
    (void)fine;
#else
    if (status == DEMO_OK && fine && !mesh_is_live(demo->crate_fine))
        status = demo_read_mesh(demo, &demo->staged_fine, DEMO_FINE_MODEL);
#endif
    return status;
}

demo_status_t demo_load_detail(demo_t *demo, bool fine, bool stream)
{
    if (!demo || !demo->host.asset_root || !mesh_is_live(demo->crate_mesh))
        return DEMO_ERR_ARG;
    demo_status_t status = DEMO_OK;
    if (!stream && !mesh_is_live(demo->crate_trim))
        status = demo_load_mesh(demo, &demo->crate_trim, &demo->staged_trim, DEMO_TRIM_MODEL);
#ifdef NN3D_ROVER_THIN
    (void)fine;
#else
    if (!stream && status == DEMO_OK && fine && !mesh_is_live(demo->crate_fine))
        status = demo_load_mesh(demo, &demo->crate_fine, &demo->staged_fine, DEMO_FINE_MODEL);
#endif
    if (status == DEMO_OK && !texture_is_live(demo->crate_slats))
        status = demo_upload_slats(&demo->crate_slats);
    return status;
}

demo_status_t demo_begin_frame(demo_t *demo, float frame_s)
{
    if (!demo || !demo->host.input || !isfinite(frame_s) || frame_s < 0)
        return DEMO_ERR_ARG;
    demo_pad_feedback(demo->host.input, frame_s);
    DEMO_TRY(demo_apply_edges(demo));
    if (demo->chase) {
        /* The boom takes pixels. Match free pitch speed without scaling mouse deltas. */
        camera_chase_t chase = demo->host.camera->cfg.chase;
        float pixels = DEMO_PAD_LOOK.pitch_rad_s * frame_s / chase.boom_per_px;
        float look_y = input_look_delta(demo->host.input, DEMO_ACTION_LOOK_Y, 1, pixels);

        DEMO_TRY(demo_from_camera(camera_add_boom(demo->host.camera, look_y)));
    }
    if (demo->chase && demo->host.truck) {
        float pixels = DEMO_PAD_LOOK.yaw_rad_s * frame_s / DEMO_TRUCK_CAMERA.yaw_per_px;
        float look_x = input_look_delta(demo->host.input, DEMO_ACTION_LOOK_X, 1, pixels);
        DEMO_TRY(demo_from_camera(camera_add_yaw(demo->host.camera, look_x)));
    } else {
        DEMO_TRY(demo_from_control(control_look_frame(demo->host.control, frame_s, NULL)));
    }
    DEMO_TRY(demo_from_control(control_latch(demo->host.control)));
    scene_update(demo->host.scene);
    return DEMO_OK;
}

demo_status_t demo_substep(demo_t *demo, float dt_s)
{
    if (demo == NULL || dt_s <= 0.0f)
        return DEMO_ERR_ARG;
    vec3_t before = vec_zero();
    if (demo->host.truck)
        DEMO_TRY(demo_from_scene(scene_position(demo->host.scene, &before, demo->player.node)));
    DEMO_TRY(demo_from_control(control_drive(demo->host.control, dt_s)));
    DEMO_TRY(demo_from_physics(physics_step(demo->host.physics, &demo->terrain, dt_s)));
    if (demo->host.truck)
        DEMO_TRY(demo_sync_wheels(demo, before));
    vec3_t velocity = vec_zero();
    DEMO_TRY(demo_from_physics(physics_velocity(demo->host.physics, &velocity, demo->player.body)));
    DEMO_TRY(demo_step_windsock(demo, velocity, dt_s));
    DEMO_TRY(demo_emit_dust(demo, velocity, dt_s));
    DEMO_TRY(demo_from_particle(particle_step(&demo->dust, dt_s)));
    DEMO_TRY(demo_sync_dust(demo));
    scene_update(demo->host.scene);
    return DEMO_OK;
}

demo_status_t demo_finish_frame(demo_t *demo, float elapsed_s)
{
    if (demo == NULL || demo->host.camera == NULL)
        return DEMO_ERR_ARG;
    camera_obstacles_t obstacles = { .world = demo->host.physics, .terrain = &demo->terrain };
    DEMO_TRY(demo_from_camera(camera_step_chase(demo->host.camera, demo->host.scene, obstacles,
                                                elapsed_s)));
    if (demo->show_grass || demo->wet_track)
        demo->grass_time_s += elapsed_s;
    demo->shadow_notice_s = fmaxf(0, demo->shadow_notice_s - elapsed_s);
    if (demo->daylight_active)
        demo->sky_hour = fmodf(demo->sky_hour + elapsed_s * DEMO_HOURS_PER_S, DEMO_DAY_H);
    scene_update(demo->host.scene);
    if (demo->flutter_voice) {
        DEMO_TRY(demo_follow_cloth(demo));
    }
    return demo_wind_volume(demo);
}

demo_status_t demo_rebuild(demo_t *demo)
{
    if (demo == NULL)
        return DEMO_ERR_ARG;
    pennant_deinit(&demo->pennant);
    if (scene_init(demo->host.scene) != SCENE_OK)
        return DEMO_ERR_SCENE;
    if (physics_init(demo->host.physics, demo->host.scene) != PHYSICS_OK)
        return DEMO_ERR_PHYSICS;
    demo_status_t status = demo_init_rig(demo);
    if (status != DEMO_OK)
        return status;
    return demo_build(demo);
}

demo_status_t demo_reset(demo_t *demo)
{
    if (demo == NULL)
        return DEMO_ERR_ARG;
    DEMO_TRY(demo_stop_flutter(demo));
    DEMO_TRY(demo_to_chase(demo));
    DEMO_TRY(demo_reset_dust(demo));
    DEMO_TRY(demo_still(demo, &demo->player));
    if (demo->host.truck) {
        demo->wheels = (wheel_motion_t){0};
        if (wheel_rig_reset(demo->host.scene, &demo->terrain, &demo->rig, demo->wheels) != WHEEL_OK)
            return DEMO_ERR_SCENE;
    }
    windsock_reset(&demo->windsock);
    DEMO_TRY(demo_sync_windsock(demo));
    for (size_t idx = 0; idx < demo->course.prop_count; idx++)
        DEMO_TRY(demo_still(demo, &demo->props[idx]));
    scene_update(demo->host.scene);
    DEMO_TRY(demo_from_camera(camera_update_obstructed(demo->host.camera, demo->host.scene,
                                                      &demo->terrain, demo->host.physics)));
    scene_update(demo->host.scene);
    return demo_from_scene(scene_snapshot(demo->host.scene));
}

demo_status_t demo_set_chase(demo_t *demo, bool chase)
{
    if (!demo || !demo->host.camera)
        return DEMO_ERR_ARG;
    if (chase == demo->chase)
        return DEMO_OK;
    return chase ? demo_to_chase(demo) : demo_to_free(demo);
}

bool demo_is_chasing(const demo_t *demo)
{
    if (demo == NULL)
        return false;
    return demo->chase;
}

bool demo_shows_colliders(const demo_t *demo)
{
    if (demo == NULL)
        return false;
    return demo->show_colliders;
}

static render_env_t demo_linear_env(void)
{
    render_env_t env = DEMO_ENV;
    env.clear_color = color_linear_rgb(env.clear_color);
    env.fog_color = color_linear_rgb(env.fog_color);
    env.line_color = color_linear_rgb(env.line_color);
    env.ambient = color_srgb_to_linear(env.ambient);
    env.sky_ambient = vec_scale(env.fog_color, env.ambient);
    /* A white surface facing the sun should remain white under the neutral preset. */
    env.sun_intensity = 1 - env.ambient;
    return env;
}

static render_env_t demo_apply_preset(render_env_t env, demo_output_t output)
{
    demo_preset_t preset = demo_preset(output);
    assert(preset.exposure > 0 && preset.light_scale > 0);
    env.sun_intensity *= preset.light_scale;
    env.ambient *= preset.light_scale;
    env.sky_ambient = vec_scale(env.sky_ambient, preset.light_scale);
    env.sky_intensity *= preset.light_scale;
    env.exposure = preset.exposure;
    env.tone = preset.tone;
    return env;
}

static demo_status_t demo_validate_host(demo_host_t host)
{
    if (host.scene == NULL || host.physics == NULL || host.camera == NULL)
        return DEMO_ERR_ARG;
    if (host.control == NULL || host.input == NULL || host.asset_root == NULL)
        return DEMO_ERR_ARG;
    return DEMO_OK;
}

static demo_status_t demo_init_rig(demo_t *demo)
{
    control_cfg_t control = {
        .scene = demo->host.scene,
        .physics = demo->host.physics,
        .input = demo->host.input,
        .actions = DEMO_CONTROL_ACTIONS,
        .pad_look = DEMO_PAD_LOOK,
        .tuning = DEMO_CONTROL_TUNING
    };

    camera_cfg_t camera = DEMO_CAMERA;
    if (demo->host.truck)
        camera.chase = DEMO_TRUCK_CAMERA;
    if (demo->host.camera_motion) {
        camera.motion = DEMO_MOTION;
        camera.motion.full_speed_mps = demo->host.truck ? DEMO_TRUCK_DRIVE.max_speed_mps :
                                                         control.tuning.max_speed_mps;
    }
    DEMO_TRY(demo_from_camera(camera_init(demo->host.camera, camera)));
    return demo_from_control(control_init(demo->host.control, control));
}

static demo_status_t demo_load(demo_t *demo)
{
    assert(demo != NULL);
    /* demo_init tears down every populated slot if a later asset fails. */
    demo_status_t status = demo_load_sound(demo, &demo->switch_sound, "switch.wav");
    if (status != DEMO_OK)
        return status;
    status = demo_load_sound(demo, &demo->breeze, "breeze.wav");
    if (status != DEMO_OK)
        return status;
    status = demo_load_sound(demo, &demo->gust, "gust.wav");
    if (status != DEMO_OK)
        return status;
    status = demo_from_audio(audio_set_volume(MIXER_AMBIENCE, 0));
    if (status != DEMO_OK)
        return status;
    if (demo->host.truck) {
        DEMO_TRY(demo_load_truck(demo));
    } else {
        DEMO_TRY(demo_load_mesh(demo, &demo->rover_mesh, NULL, "meshes/rover.obj"));
        DEMO_TRY(demo_load_texture(demo, &demo->rover_tex, "textures/rover.bmp", TEXTURE_SRGB));
        DEMO_TRY(demo_load_finish(demo));
    }
    DEMO_TRY(demo_load_mesh(demo, &demo->crate_mesh, NULL, "meshes/crate.obj"));
    DEMO_TRY(demo_load_texture(demo, &demo->crate_tex, "textures/crate.bmp", TEXTURE_SRGB));
    DEMO_TRY(demo_load_rock(demo));
    DEMO_TRY(demo_load_marker(demo));
    DEMO_TRY(demo_load_terrain(demo));
    return demo_load_sky(demo);
}

static demo_status_t demo_load_sound(const demo_t *demo, audio_sound_t **out, const char *tail)
{
    assert(demo && tail);
    assert(out && !*out);
    char path[PATH_BYTES] = {0};
    demo_status_t joined = demo_path(demo, path, tail);
    if (joined != DEMO_OK)
        return joined;
    return demo_from_audio(audio_sound_create(out, path));
}

static demo_status_t demo_path(const demo_t *demo, char *buf, const char *tail)
{
    if (path_join(buf, (size_t)PATH_BYTES, demo->host.asset_root, tail) != PATH_OK)
        return DEMO_ERR_LIMIT;
    return DEMO_OK;
}

static demo_status_t demo_read_mesh(const demo_t *demo, mesh_cpu_t *cpu, const char *tail)
{
    assert(demo && cpu && tail);
    if (cpu->vertices)
        return DEMO_OK;
    assert(!cpu->indices);
    char path[PATH_BYTES] = {0};
    DEMO_TRY(demo_path(demo, path, tail));
    return mesh_cpu_parse_obj(cpu, path) == MESH_OK ? DEMO_OK : DEMO_ERR_IO;
}

static demo_status_t demo_load_mesh(const demo_t *demo, mesh_t *mesh, mesh_cpu_t *staged,
                                    const char *tail)
{
    assert(demo && mesh && tail);
    mesh_cpu_t local = {0};
    mesh_cpu_t *cpu = staged ? staged : &local;
    demo_status_t status = demo_read_mesh(demo, cpu, tail);
    if (status != DEMO_OK)
        return status;
    mesh_status_t uploaded = mesh_upload(mesh, cpu);
    mesh_cpu_deinit(cpu);
    if (uploaded != MESH_OK)
        return DEMO_ERR_IO;
    assert(mesh_is_live(*mesh));
    return DEMO_OK;
}

static demo_status_t demo_load_texture(const demo_t *demo, texture_t *texture, const char *tail,
                                       texture_space_t space)
{
    assert(demo != NULL && texture != NULL && tail != NULL);
    char path[PATH_BYTES] = {0};

    DEMO_TRY(demo_path(demo, path, tail));
    texture_status_t status = texture_load_2d(texture, path, space);
    if (status != TEXTURE_OK)
        return DEMO_ERR_IO;
    assert(texture_is_live(*texture));
    return DEMO_OK;
}

static demo_status_t demo_load_rock(demo_t *demo)
{
    assert(demo);
    const char *original = "textures/rock.bmp";
#ifdef NN3D_ROVER_KTX2
    char blocks[PATH_BYTES] = {0};
    char fallback[PATH_BYTES] = {0};
    DEMO_TRY(demo_path(demo, blocks, "rock.ktx2"));
    DEMO_TRY(demo_path(demo, fallback, original));
    texture_status_t status = texture_load_ktx2(&demo->rock_tex, blocks, fallback, TEXTURE_SRGB);
    return status == TEXTURE_OK ? DEMO_OK : DEMO_ERR_IO;
#else
    return demo_load_texture(demo, &demo->rock_tex, original, TEXTURE_SRGB);
#endif
}

static demo_status_t demo_load_finish(demo_t *demo)
{
    assert(demo);
    scene_material_t *finish = &demo->metal_finish;
    *finish = DEMO_OUTDOOR;
    finish->ggx = true;
    finish->metallic = 1;
    finish->roughness = 1;
    finish->normal_scale = 1;
    finish->occlusion_strength = 1;
    finish->emissive = vec_make(1, 1, 1);
    finish->emissive_strength = DEMO_LAMP_STRENGTH;
    DEMO_TRY(demo_load_texture(demo, &finish->normal_map, "textures/rover_normal.bmp",
                               TEXTURE_LINEAR));
    DEMO_TRY(demo_load_texture(demo, &finish->metallic_roughness, "textures/rover_packed.bmp",
                               TEXTURE_LINEAR));
    return demo_load_texture(demo, &finish->emissive_map, "textures/rover_lamps.bmp", TEXTURE_SRGB);
}

demo_status_t demo_set_metal(demo_t *demo, bool enabled)
{
    if (!demo || !demo->host.scene)
        return DEMO_ERR_ARG;
    scene_material_t finish = enabled ? demo->metal_finish : DEMO_OUTDOOR;
    scene_t *scene = demo->host.scene;
    size_t node = demo->player.node;
    if (demo->host.truck) {
        DEMO_TRY(demo_from_scene(scene_resolve_ref(scene, &node, demo->rig.body)));
        finish = demo->steel;
        if (!enabled)
            finish.metallic = 0;
    }
    scene_status_t status = scene_set_material(scene, node, finish);
    if (status != SCENE_OK)
        return demo_from_scene(status);
    demo->metal = enabled;
    return DEMO_OK;
}

static demo_status_t demo_upload_slats(texture_t *out)
{
    assert(out);
    uint8_t pixels[DEMO_PANEL_PX * DEMO_PANEL_PX][DEMO_RGBA] = {0};
    size_t edge = DEMO_PANEL_PX - 1;
    for (size_t i = 0; i < DEMO_PANEL_PX * DEMO_PANEL_PX; ++i) {
        size_t x = i % DEMO_PANEL_PX;
        size_t y = i / DEMO_PANEL_PX;
        bool rim = x == 0 || x == edge || y == 0 || y == edge;
        memcpy(pixels[i], rim ? DEMO_RIM : DEMO_WOOD, DEMO_RGBA);
        if (!rim && y % DEMO_PLANK_PX == 0)
            pixels[i][DEMO_ALPHA] = 0;
    }
    texture_rgba8_t image = {
        .pixels = pixels[0], .bytes = sizeof(pixels),
        .width_px = DEMO_PANEL_PX, .height_px = DEMO_PANEL_PX
    };
    texture_status_t loaded = texture_upload_rgba(out, image, TEXTURE_SRGB);
    return loaded == TEXTURE_OK ? DEMO_OK : DEMO_ERR_IO;
}

static demo_status_t demo_load_truck(demo_t *demo)
{
    assert(demo && !demo->truck && !demo->truck_gpu);
    char path[PATH_BYTES] = {0};
    DEMO_TRY(demo_path(demo, path, "meshes/public-truck.glb"));
    gltf_status_t status = gltf_asset_create(&demo->truck, path);
    return demo_finish_model(&demo->truck_gpu, demo->truck, status, path);
}

static demo_status_t demo_load_marker(demo_t *demo)
{
    assert(demo && !demo->marker && !demo->marker_gpu);
    char path[PATH_BYTES] = {0};
    DEMO_TRY(demo_path(demo, path, DEMO_MARKER_MODEL));
    gltf_status_t status = gltf_asset_create(&demo->marker, path);
    return demo_finish_model(&demo->marker_gpu, demo->marker, status, path);
}

static demo_status_t demo_finish_model(gltf_gpu_t **gpu, gltf_asset_t *asset,
                                       gltf_status_t status, const char *path)
{
    assert(gpu && !*gpu && path);
    if (status == GLTF_OK)
        status = gltf_gpu_create(gpu, asset);
    if (status != GLTF_OK) {
        fprintf(stderr, "%s failed to load (glTF status %d)\n", path, status);
        return DEMO_ERR_IO;
    }
    return DEMO_OK;
}

static demo_status_t demo_load_terrain(demo_t *demo)
{
    char path[PATH_BYTES];
    mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };

    DEMO_TRY(demo_path(demo, path, "textures/terrain_height.bmp"));
    if (terrain_init_image(&demo->terrain, path, DEMO_TERRAIN_CELL_M, DEMO_HEIGHT_SCALE_M)
        != TERRAIN_OK)
        return DEMO_ERR_IO;
    DEMO_TRY(demo_load_terrain_color(demo, &demo->terrain_tex));
    if (terrain_build_mesh(&demo->terrain, &cpu) != TERRAIN_OK)
        return DEMO_ERR_IO;

    mesh_status_t uploaded = demo->host.meshlets ?
                             mesh_upload_meshlets(&demo->terrain_mesh, &cpu, 1) :
                             mesh_upload(&demo->terrain_mesh, &cpu);
    mesh_cpu_deinit(&cpu);
    if (uploaded != MESH_OK)
        return DEMO_ERR_IO;
    return DEMO_OK;
}

static demo_status_t demo_load_terrain_color(const demo_t *demo, texture_t *texture)
{
    assert(demo && texture);
    char path[PATH_BYTES] = {0};
    if (demo_path(demo, path, "textures/terrain.pack") != DEMO_OK)
        return DEMO_ERR_IO;
    asset_pack_t *pack = NULL;
    asset_pack_error_t error = {0};
    if (asset_pack_create_detailed(&pack, &error, path) != ASSET_PACK_OK) {
        fprintf(stderr, "%s: pack record %zu, %s\n", path, error.record, error.field);
        return DEMO_ERR_IO;
    }
    const char *key = "terrain_color.png";
    size_t size = 0;
    asset_pack_status_t found = asset_pack_size(pack, &size, key);
    uint8_t *bytes = NULL;
    if (found == ASSET_PACK_OK)
        bytes = malloc(size);
    texture_status_t uploaded = TEXTURE_ERR_DECODE;
    if (bytes != NULL && asset_pack_read(pack, bytes, size, key) == ASSET_PACK_OK)
        uploaded = texture_load_2d_memory(texture, bytes, size, TEXTURE_SRGB);
    free(bytes);
    asset_pack_destroy(pack);
    if (uploaded != TEXTURE_OK)
        return DEMO_ERR_IO;
    return DEMO_OK;
}

static demo_status_t demo_load_sky(demo_t *demo)
{
    char storage[TEXTURE_CUBE_FACES][PATH_BYTES];
    const char *paths[TEXTURE_CUBE_FACES];

    for (size_t face = 0; face < (size_t)TEXTURE_CUBE_FACES; face++) {
        DEMO_TRY(demo_path(demo, storage[face], DEMO_SKY_TAILS[face]));
        paths[face] = storage[face];
    }
    if (skybox_load(&demo->sky, paths) != SKYBOX_OK)
        return DEMO_ERR_IO;
    return DEMO_OK;
}

static demo_status_t demo_build(demo_t *demo)
{
    scene_t *scene = demo->host.scene;

    DEMO_TRY(demo_add_terrain(demo));
    DEMO_TRY(demo_add_marker(demo));
    for (size_t idx = 0; idx < demo->course.prop_count; idx++)
        DEMO_TRY(demo_add_prop(demo, &demo->props[idx], demo->course.props[idx]));
    DEMO_TRY(demo_add_player(demo));
    DEMO_TRY(demo_init_dust(demo));
    size_t roof = demo->player.node;
    if (demo->host.truck)
        DEMO_TRY(demo_from_scene(scene_resolve_ref(scene, &roof, demo->rig.body)));
    DEMO_TRY(demo_add_mast(demo, roof));
    DEMO_TRY(demo_add_windsock(demo, roof));
    DEMO_TRY(demo_from_scene(scene_add(scene, &demo->camera_node, NN_NONE)));
    demo->host.planar = demo->host.planar && demo->course.has_panel;
    if (demo->host.planar)
        DEMO_TRY(demo_add_panel(demo));
    return demo_reset(demo);
}

static demo_status_t demo_add_panel(demo_t *demo)
{
    scene_t *scene = demo->host.scene;
    const course_panel_t layout = demo->course.panel;
    size_t panel = NN_NONE;
    demo_look_t look = {
        .scale = layout.size_m, .mesh = demo->crate_mesh, .texture = demo->rock_tex
    };
    DEMO_TRY(demo_add_drawn(demo, &panel, NN_NONE, look));
    scene_material_t finish = {.tint = layout.tint, .no_shadow = true};
    DEMO_TRY(demo_from_scene(scene_set_material(scene, panel, finish)));
    vec3_t centre = demo_rest(demo, layout.x_m, layout.z_m, layout.size_m.y * DEMO_HALF);
    DEMO_TRY(demo_from_scene(scene_set_position(scene, panel, centre)));
    demo->mirror = (planar_surface_t){
        .point = vec_make(0, DEMO_HALF, 0),
        .normal = vec_up(), .strength = layout.mix, .preset = demo->host.planar_preset
    };
    return demo_from_scene(scene_capture_ref(scene, &demo->mirror.node, panel));
}

static demo_status_t demo_add_terrain(demo_t *demo)
{
    demo_look_t look = {
        .scale = vec_make(1.0f, 1.0f, 1.0f),
        .mesh = demo->terrain_mesh,
        .texture = demo->terrain_tex
    };

    DEMO_TRY(demo_add_drawn(demo, &demo->terrain_node, NN_NONE, look));
    if (demo->host.grain.strength == 0)
        return DEMO_OK;
    scene_material_t ground = DEMO_OUTDOOR;
    ground.grain = demo->host.grain;
    return demo_from_scene(scene_set_material(demo->host.scene, demo->terrain_node, ground));
}

static demo_status_t demo_add_marker(demo_t *demo)
{
    assert(demo && demo->marker_gpu);
    char path[PATH_BYTES] = {0};
    demo_status_t status = demo_path(demo, path, "marker-world.json");
    if (status != DEMO_OK)
        return status;
    world_t *world = malloc(sizeof(*world));
    if (world == NULL)
        return DEMO_ERR_IO;
    world_error_t error = {0};
    world_status_t result = world_read_file(world, &error, path);
    status = DEMO_ERR_IO;
    if (result == WORLD_OK) {
        world_assets_t assets = {.resolve = demo_resolve_marker, .user = demo};
        result = world_place(demo->host.scene, &error, world, assets);
        status = result == WORLD_ERR_CAPACITY ? DEMO_ERR_LIMIT : DEMO_ERR_SCENE;
    }
    free(world);
    if (result == WORLD_OK)
        return DEMO_OK;
    enum { DEMO_DIAGNOSTIC_BYTES = PATH_BYTES + 256 };
    char diagnostic[DEMO_DIAGNOSTIC_BYTES];
    if (world_format_error(diagnostic, sizeof(diagnostic), path, &error))
        fprintf(stderr, "%s\n", diagnostic);
    else
        fprintf(stderr, "%s\n", error.message);
    return status;
}

static world_model_t demo_resolve_marker(void *user, const char *relative_path)
{
    const demo_t *demo = user;
    assert(demo && relative_path);
    if (strcmp(relative_path, DEMO_MARKER_MODEL) != 0)
        return (world_model_t){0};
    return (world_model_t){.asset = demo->marker, .gpu = demo->marker_gpu};
}

static demo_status_t demo_add_prop(demo_t *demo, demo_slot_t *slot, course_prop_t prop)
{
    vec3_t half = vec_scale(prop.size_m, DEMO_HALF);
    demo_look_t look = {
        .scale = prop.size_m,
        .mesh = demo->crate_mesh,
        .texture = course_skin_texture(demo, prop.skin)
    };

    assert(slot != NULL);
    assert(half.x > 0 && half.y > 0 && half.z > 0);
    DEMO_TRY(demo_add_drawn(demo, &slot->node, NN_NONE, look));

    physics_desc_t desc = {
        .node = slot->node,
        .shape = PHYSICS_SHAPE_AABB,
        .half_m = half,
        .inverse_mass = prop.dynamic ? DEMO_UNIT_MASS : 0.0f,
        .restitution = prop.dynamic ? DEMO_PUSH_RESTITUTION : 0.0f,
        .friction = DEMO_FRICTION
    };
    DEMO_TRY(demo_from_physics(physics_add(demo->host.physics, &slot->body, desc)));
    slot->rotation = prop.rotation;
    slot->spawn = demo_rest(demo, prop.x_m, prop.z_m, half.y);
    return demo_from_scene(scene_set_position(demo->host.scene, slot->node, slot->spawn));
}

static demo_status_t demo_add_player(demo_t *demo)
{
    demo_slot_t *player = &demo->player;
    physics_world_t *world = demo->host.physics;
    bool truck = demo->host.truck;
    if (truck) {
        DEMO_TRY(demo_add_truck(demo));
    } else {
        demo_look_t look = {
            .scale = vec_make(1, 1, 1), .mesh = demo->rover_mesh, .texture = demo->rover_tex
        };
        DEMO_TRY(demo_add_drawn(demo, &player->node, NN_NONE, look));
    }
    DEMO_TRY(demo_set_metal(demo, demo->metal));
    physics_desc_t desc = {
        .node = player->node,
        .shape = truck ? PHYSICS_SHAPE_AABB : PHYSICS_SHAPE_SPHERE,
        .radius_m = truck ? 0 : DEMO_PLAYER_RADIUS_M,
        .half_m = truck ? DEMO_TRUCK_HALF_M : vec_zero(),
        .inverse_mass = DEMO_UNIT_MASS,
        .friction = DEMO_FRICTION,
        .max_horizontal_mps = truck ? DEMO_TRUCK_DRIVE.max_speed_mps : DEMO_MAX_SPEED_MPS
    };
    DEMO_TRY(demo_from_physics(physics_add(world, &player->body, desc)));
    if (truck)
        DEMO_TRY(demo_from_physics(physics_set_bounds(world, player->body, &DEMO_TRUCK_BOUNDS)));
    player->rotation = demo->course.player_rotation;
    player->spawn = demo_rest(demo, demo->course.player_x, demo->course.player_z,
                              truck ? desc.half_m.y : desc.radius_m);
    return demo_from_scene(scene_set_position(demo->host.scene, player->node, player->spawn));
}

static demo_status_t demo_add_truck(demo_t *demo)
{
    scene_t *scene = demo->host.scene;
    DEMO_TRY(demo_from_scene(scene_add(scene, &demo->player.node, NN_NONE)));
    gltf_instance_t instance = {0};
    gltf_placement_t place = {
        .parent = demo->player.node, .gpu = demo->truck_gpu, .instance = &instance
    };
    size_t needed = 0;
    gltf_status_t status = gltf_scene_add(scene, &needed, demo->truck, place);
    if (status == GLTF_ERR_CAPACITY)
        return DEMO_ERR_LIMIT;
    wheel_rig_t *rig = &demo->rig;
    *rig = (wheel_rig_t){
        .count = sizeof(DEMO_WHEELS) / sizeof(DEMO_WHEELS[0]),
        .wheelbase_m = DEMO_TRUCK_DRIVE.wheelbase_m,
        .pitch_limit_rad = DEMO_TRUCK_PITCH_LIMIT_RAD,
        .roll_limit_rad = DEMO_TRUCK_ROLL_LIMIT_RAD
    };
    if (status != GLTF_OK || gltf_instance_find(&instance, &rig->body, "Body") != GLTF_OK)
        return DEMO_ERR_SCENE;
    DEMO_TRY(demo_from_scene(scene_capture_ref(scene, &rig->anchor, demo->player.node)));
    size_t node = NN_NONE;
    DEMO_TRY(demo_from_scene(scene_resolve_ref(scene, &node, rig->body)));
    demo->steel = scene->nodes[node].material;
    for (size_t i = 0; i < rig->count; ++i) {
        nn_ref_t *pivot = &rig->wheels[i].node;
        if (gltf_instance_find(&instance, pivot, DEMO_WHEELS[i].name) != GLTF_OK)
            return DEMO_ERR_SCENE;
        DEMO_TRY(demo_from_scene(scene_resolve_ref(scene, &node, *pivot)));
        DEMO_TRY(demo_from_scene(scene_position(scene, &rig->wheels[i].hub_m, node)));
        rig->wheels[i].radius_m = DEMO_TIRE_RADIUS_M;
        rig->wheels[i].travel_m = DEMO_TRAVEL_M;
        rig->wheels[i].steers = DEMO_WHEELS[i].steers;
    }
    return DEMO_OK;
}

static demo_status_t demo_sync_wheels(demo_t *demo, vec3_t before)
{
    scene_t *scene = demo->host.scene;
    vec3_t after = vec_zero();
    vec3_t angles = vec_zero();
    bool grounded = false;
    DEMO_TRY(demo_from_scene(scene_position(scene, &after, demo->player.node)));
    DEMO_TRY(demo_from_scene(scene_euler(scene, &angles, demo->player.node)));
    DEMO_TRY(demo_from_physics(physics_grounded(demo->host.physics, &grounded, demo->player.body)));
    demo->wheels.airborne = !grounded;
    if (demo->chase)
        demo->wheels.steer_rad = demo->host.control->vehicle.steer_rad;
    demo->wheels.distance_m += control_vehicle_moved(before, after, angles.y);
    if (wheel_rig_step(scene, &demo->terrain, &demo->rig, demo->wheels) != WHEEL_OK)
        return DEMO_ERR_SCENE;
    return DEMO_OK;
}

static demo_status_t demo_add_mast(demo_t *demo, size_t roof)
{
    assert(demo != NULL);
    demo->mast_tip = demo->host.truck ? DEMO_TRUCK_MAST_TIP : DEMO_MAST_TIP;
    float height = demo->mast_tip.y - (demo->host.truck ? DEMO_TRUCK_ROOF_Y : DEMO_ROOF_Y);
    demo_look_t look = {
        .scale = vec_make(DEMO_MAST_WIDTH_M, height, DEMO_MAST_WIDTH_M),
        .mesh = demo->crate_mesh,
        .texture = demo->rock_tex
    };
    size_t mast = NN_NONE;
    DEMO_TRY(demo_add_drawn(demo, &mast, roof, look));
    vec3_t centre = demo->mast_tip;
    centre.y -= height * DEMO_HALF;
    return demo_from_scene(scene_set_position(demo->host.scene, mast, centre));
}

static demo_status_t demo_add_windsock(demo_t *demo, size_t roof)
{
    assert(demo != NULL);
    if (windsock_init(&demo->windsock, &DEMO_WINDSOCK) != WINDSOCK_OK)
        return DEMO_ERR_SCENE;
    scene_t *scene = demo->host.scene;
    demo_look_t look = {
        .scale = vec_make(1, 1, 1),
        .mesh = demo->crate_mesh,
        .texture = demo->rock_tex
    };
    /* Siblings share the rover frame without inheriting the pole's nonuniform scale. */
    for (size_t i = 0; i < DEMO_WINDSOCK_BANDS; i++) {
        size_t node = NN_NONE;
        DEMO_TRY(demo_add_drawn(demo, &node, roof, look));
        scene_material_t cloth = {
            .tint = DEMO_STRIPES[i % DEMO_STRIPE_COLORS], .fog_per_m = DEMO_CLOTH_FOG_PER_M
        };
        DEMO_TRY(demo_from_scene(scene_set_material(scene, node, cloth)));
        DEMO_TRY(demo_from_scene(scene_capture_ref(scene, &demo->wind_nodes[i], node)));
    }
    return DEMO_OK;
}

static demo_status_t demo_step_windsock(demo_t *demo, vec3_t velocity, float dt_s)
{
    assert(demo != NULL && dt_s > 0);
    /* The air is still in world space, so all of the airflow comes from driving. */
    mat4_t world = mat_identity();
    DEMO_TRY(demo_from_scene(scene_world(demo->host.scene, &world, demo->player.node)));
    vec3_t wind = windsock_airflow(world, velocity, vec_zero());
    if (windsock_step(&demo->windsock, wind, dt_s) != WINDSOCK_OK)
        return DEMO_ERR_SCENE;
    return demo_sync_windsock(demo);
}

static demo_status_t demo_sync_windsock(demo_t *demo)
{
    assert(demo != NULL);
    windsock_pose_t pose = windsock_pose(&demo->windsock, demo->mast_tip);
    scene_t *scene = demo->host.scene;
    for (size_t i = 0; i < DEMO_WINDSOCK_BANDS; i++) {
        size_t node = NN_NONE;
        DEMO_TRY(demo_from_scene(scene_resolve_ref(scene, &node, demo->wind_nodes[i])));
        windsock_transform_t band = pose.bands[i];
        DEMO_TRY(demo_from_scene(scene_set_position(scene, node, band.position)));
        DEMO_TRY(demo_from_scene(scene_set_rotation(scene, node, band.rotation)));
        DEMO_TRY(demo_from_scene(scene_set_scale(scene, node, band.scale)));
    }
    return DEMO_OK;
}

static demo_status_t demo_add_drawn(demo_t *demo, size_t *out_node, size_t parent,
                                    demo_look_t look)
{
    scene_t *scene = demo->host.scene;

    assert(out_node != NULL);
    DEMO_TRY(demo_from_scene(scene_add(scene, out_node, parent)));
    DEMO_TRY(demo_from_scene(scene_set_scale(scene, *out_node, look.scale)));
    DEMO_TRY(demo_from_scene(scene_set_material(scene, *out_node, DEMO_OUTDOOR)));
    return demo_from_scene(scene_set_drawable(scene, *out_node, look.mesh, look.texture));
}

static texture_t course_skin_texture(const demo_t *demo, course_skin_t skin)
{
    if (skin == COURSE_SKIN_ROCK)
        return demo->rock_tex;
    return demo->crate_tex;
}

static vec3_t demo_rest(const demo_t *demo, float x_m, float z_m, float lift_m)
{
    float ground_m = 0.0f;

    if (terrain_surface_height(&demo->terrain, &ground_m, x_m, z_m) != TERRAIN_OK)
        ground_m = 0.0f;
    return vec_make(x_m, ground_m + lift_m, z_m);
}

static void demo_pad_feedback(const input_t *in, float frame_s)
{
    assert(in != NULL);
    bool stop = input_is_pressed(in, DEMO_ACTION_STOP_RUMBLE);
    if (stop || input_is_pressed(in, DEMO_ACTION_RUMBLE)) {
        float scale = stop ? 0 : DEMO_HALF;
        entry_status_t result = entry_rumble(1, 1, DEMO_PULSE_MS, scale);
        fprintf(stderr, "rumble scale=%g result=%d\n", scale, result);
    }
    bool pressed = input_is_pressed(in, DEMO_ACTION_JUMP);
    if (pressed || input_is_pressed(in, DEMO_ACTION_SAMPLE)) {
        fprintf(stderr, "frame_s=%g forward=%g strafe=%g look=(%g,%g) jump=%g pressed=%d\n",
                frame_s, input_axis(in, DEMO_ACTION_FORWARD), input_axis(in, DEMO_ACTION_STRAFE),
                input_axis(in, DEMO_ACTION_LOOK_X), input_axis(in, DEMO_ACTION_LOOK_Y),
                input_axis(in, DEMO_ACTION_JUMP), pressed);
    }
}

static demo_status_t demo_cycle_filter(demo_t *demo)
{
    assert(demo != NULL);
    demo_filter_t next = (demo_filter_t)((demo->filter + 1) % DEMO_FILTER_COUNT);
    float amount = DEMO_FILTERS[next].anisotropy;
    if (amount != DEMO_FILTERS[demo->filter].anisotropy) {
        texture_status_t status = texture_set_anisotropy(demo->terrain_tex, amount);
        if (status != TEXTURE_OK)
            return DEMO_ERR_ARG;
        demo->anisotropic = texture_anisotropy(demo->terrain_tex) > 1;
    }
    demo->filter = next;
    return DEMO_OK;
}

static demo_status_t demo_apply_edges(demo_t *demo)
{
    assert(demo != NULL && demo->host.input != NULL);
    const input_t *in = demo->host.input;

    bool toggle = input_is_pressed(in, DEMO_ACTION_TOGGLE);
    if (toggle) {
        DEMO_TRY(demo_switch_cue(demo));
        DEMO_TRY(demo_set_chase(demo, !demo->chase));
    }
    if (input_is_pressed(in, DEMO_ACTION_OUTPUT))
        demo->output = (demo_output_t)((demo->output + 1) % DEMO_OUTPUT_COUNT);
    if (input_is_pressed(in, DEMO_ACTION_BLOOM))
        demo->bloom = (demo_bloom_t)((demo->bloom + 1) % DEMO_BLOOM_COUNT);
    if (input_is_pressed(in, DEMO_ACTION_FILTER))
        DEMO_TRY(demo_cycle_filter(demo));
    if (input_is_pressed(in, DEMO_ACTION_MATERIAL))
        DEMO_TRY(demo_set_metal(demo, !demo->metal));
    if (input_is_pressed(in, DEMO_ACTION_LIGHTS))
        demo->lights = !demo->lights;
    if (input_is_pressed(in, DEMO_ACTION_DAYLIGHT)) {
        demo->daylight_active = !demo->daylight_active;
        demo->sky_hour = DEMO_NOON_H;
    }
    if (input_is_pressed(in, DEMO_ACTION_RESET))
        return demo_reset(demo);
    demo_apply_shadow_edges(demo, in);
    DEMO_TRY(demo_apply_pennant_edge(demo, in));
    demo_apply_visibility_edges(demo, in);
    if (input_is_pressed(in, DEMO_ACTION_GUST)) {
        pennant_status_t flag = pennant_gust(&demo->pennant);
        if (flag != PENNANT_OK)
            return DEMO_ERR_SCENE;
        windsock_gust(&demo->windsock);
        demo->shadow_notice_s = 0;
        return demo_wind_cue(demo);
    }
    return DEMO_OK;
}

static void demo_apply_visibility_edges(demo_t *demo, const input_t *in)
{
    assert(demo && in);
    if (input_is_pressed(in, DEMO_ACTION_DEBUG))
        demo->show_colliders = !demo->show_colliders;
    if (input_is_pressed(in, DEMO_ACTION_GRASS))
        demo->show_grass = !demo->show_grass;
    if (input_is_pressed(in, DEMO_ACTION_QUEUE))
        demo->show_queue = !demo->show_queue;
}

static demo_status_t demo_apply_pennant_edge(demo_t *demo, const input_t *in)
{
    assert(demo && in);
    if (!input_is_pressed(in, DEMO_ACTION_PENNANT))
        return DEMO_OK;
    char path[PATH_BYTES] = {0};
    DEMO_TRY(demo_path(demo, path, "meshes/pennant.gltf"));
    vec3_t base = demo_rest(demo, DEMO_PENNANT_X_M, DEMO_PENNANT_Z_M, 0);
    pennant_status_t flag = pennant_toggle(&demo->pennant, demo->host.scene, path, base);
#ifdef NN3D_ROVER_PENNANT_CROWD
    if (flag == PENNANT_OK && !demo->pennant.line)
        flag = pennant_add_line(&demo->pennant, demo->host.scene, &demo->terrain);
#endif
    if (flag == PENNANT_ERR_ASSET || flag == PENNANT_ERR_UPLOAD)
        return DEMO_ERR_IO;
    if (flag != PENNANT_OK && flag != PENNANT_ERR_CAPACITY)
        return DEMO_ERR_SCENE;
    return DEMO_OK;
}

static void demo_apply_shadow_edges(demo_t *demo, const input_t *in)
{
    assert(demo && in);
    bool filter = input_is_pressed(in, DEMO_ACTION_SHADOWS);
    bool cascades = input_is_pressed(in, DEMO_ACTION_CASCADES);
    if (filter)
        demo->filtered_shadows = !demo->filtered_shadows;
    if (cascades)
        demo->shadow_mode = (demo_shadow_mode_t)((demo->shadow_mode + 1) % DEMO_SHADOW_COUNT);
    if (filter || cascades) {
        demo->cascade_notice = cascades;
        demo->shadow_notice_s = DEMO_SHADOW_NOTICE_S;
    }
}

static demo_status_t demo_to_chase(demo_t *demo)
{
    demo_slot_t player = demo->player;

    DEMO_TRY(demo_from_control(control_attach(demo->host.control, player.node, player.body,
                                              CONTROL_DRIVE_PHYSICS)));
    if (demo->host.truck)
        DEMO_TRY(demo_from_control(control_vehicle_bind(demo->host.control, DEMO_TRUCK_DRIVE)));
    DEMO_TRY(demo_from_camera(camera_attach(demo->host.camera, demo->host.scene,
                                            demo->camera_node, player.node)));
    demo->chase = true;
    return DEMO_OK;
}

static demo_status_t demo_to_free(demo_t *demo)
{
    scene_update(demo->host.scene);
    DEMO_TRY(demo_from_camera(camera_detach(demo->host.camera, demo->host.scene)));
    DEMO_TRY(demo_from_control(control_attach(demo->host.control, demo->camera_node, NN_NONE,
                                              CONTROL_DRIVE_KINEMATIC)));
    demo->chase = false;
    return DEMO_OK;
}

static demo_status_t demo_switch_cue(const demo_t *demo)
{
    assert(demo != NULL);
    assert(demo->switch_sound != NULL);
    audio_status_t click = audio_sound_play(demo->switch_sound);
    if (click != AUDIO_OK)
        return demo_playback_status(click);

    /* Sample the current view before the camera changes mode. */
    mixer_source_t source = {0};
    DEMO_TRY(demo_audio_source(demo, &source, demo->player.node));
    mixer_clip_t clip = audio_sound_clip(demo->switch_sound);
    mixer_request_t layer = demo_switch_request(clip, source);
    return demo_playback_status(audio_play(NULL, &layer));
}

static mixer_request_t demo_switch_request(mixer_clip_t clip, mixer_source_t source)
{
    assert(clip.samples != NULL);
    assert(clip.frames > 0);
    mixer_request_t layer = mixer_request(clip);
    layer.event = DEMO_SWITCH_EVENT;
    layer.priority = 1;
    layer.max_instances = DEMO_SWITCH_VOICES;
    layer.retrigger_frames = MIXER_RATE / DEMO_SWITCH_PER_S;
    layer.gain = DEMO_SWITCH_GAIN;
    layer.gain_max = DEMO_SWITCH_GAIN_MAX;
    layer.pitch = DEMO_SWITCH_PITCH_MIN;
    layer.pitch_max = DEMO_SWITCH_PITCH_MAX;
    layer.positioned = true;
    layer.source = source;
    return layer;
}

static demo_status_t demo_audio_source(const demo_t *demo, mixer_source_t *source, size_t node)
{
    assert(demo && demo->host.scene);
    assert(source != NULL);
    const scene_t *scene = demo->host.scene;
    mat4_t camera = mat_identity();
    DEMO_TRY(demo_from_scene(scene_world(scene, &camera, demo->camera_node)));
    vec3_t velocity = vec_zero();
    DEMO_TRY(demo_from_physics(physics_velocity(demo->host.physics, &velocity, demo->player.body)));
    vec3_t position = vec_zero();
    DEMO_TRY(demo_from_scene(scene_world_position(scene, &position, node)));
    *source = (mixer_source_t){
        .position_m = position, .velocity_mps = velocity,
        .reference_m = DEMO_CAMERA.chase.distance_m, .maximum_m = DEMO_AUDIO_RANGE_M,
        .rolloff = 1, .doppler = 1
    };
    vec3_t listener = demo_listener_velocity(demo, camera, velocity);
    return demo_playback_status(audio_set_listener(camera, listener));
}

static vec3_t demo_listener_velocity(const demo_t *demo, mat4_t camera, vec3_t vehicle_mps)
{
    assert(demo && demo->host.input);
    if (demo->chase)
        return vehicle_mps;
    const input_t *input = demo->host.input;
    vec3_t direction = control_fly_dir(mat_forward(camera),
                                       input_axis(input, DEMO_ACTION_FORWARD),
                                       input_axis(input, DEMO_ACTION_STRAFE),
                                       input_axis(input, DEMO_ACTION_RISE));
    return vec_scale(direction, DEMO_CONTROL_TUNING.fly_mps);
}

static demo_status_t demo_wind_cue(demo_t *demo)
{
    assert(demo && demo->breeze && demo->gust);
    mixer_request_t bed = mixer_request(audio_sound_clip(demo->breeze));
    bed.clips[1] = audio_sound_clip(demo->gust);
    bed.count = DEMO_WIND_VARIANTS;
    bed.event = DEMO_WIND_EVENT;
    bed.pitch = DEMO_WIND_PITCH_MIN;
    bed.pitch_max = DEMO_WIND_PITCH_MAX;
    audio_status_t status = audio_crossfade(&bed, DEMO_WIND_FADE_FRAMES);
    if (status != AUDIO_OK || demo->flutter_voice)
        return demo_playback_status(status);
    return demo_follow_cloth(demo);
}

static demo_status_t demo_follow_cloth(demo_t *demo)
{
    assert(demo && demo->gust);
    assert(demo->host.scene != NULL);
    size_t node = NN_NONE;
    nn_ref_t tail = demo->wind_nodes[DEMO_WINDSOCK_BANDS - 1];
    DEMO_TRY(demo_from_scene(scene_resolve_ref(demo->host.scene, &node, tail)));
    mixer_source_t source = {0};
    DEMO_TRY(demo_audio_source(demo, &source, node));
    if (demo->flutter_voice) {
        audio_status_t moved = audio_move(demo->flutter_voice, source.position_m,
                                           source.velocity_mps);
        if (moved == AUDIO_ERR_VOICE) {
            demo->flutter_voice = 0;
            return DEMO_OK;
        }
        return demo_playback_status(moved);
    }
    mixer_request_t flutter = mixer_request(audio_sound_clip(demo->gust));
    flutter.event = DEMO_FLUTTER_EVENT;
    flutter.gain = DEMO_FLUTTER_GAIN;
    flutter.pitch = DEMO_FLUTTER_PITCH;
    flutter.positioned = true;
    flutter.loop = true;
    flutter.source = source;
    return demo_playback_status(audio_play(&demo->flutter_voice, &flutter));
}

static demo_status_t demo_stop_flutter(demo_t *demo)
{
    assert(demo != NULL);
    if (!demo->flutter_voice)
        return DEMO_OK;
    audio_status_t stopped = audio_stop(demo->flutter_voice);
    if (stopped != AUDIO_OK && stopped != AUDIO_ERR_VOICE)
        return demo_playback_status(stopped);
    demo->flutter_voice = 0;
    return DEMO_OK;
}

static demo_status_t demo_wind_volume(demo_t *demo)
{
    assert(demo != NULL);
    /* Only a deliberate gust preview enables wind audio. Reset returns to quiet driving. */
    float gain = demo->windsock.gust ? DEMO_WIND_GAIN * demo->windsock.fullness : 0;
    if (gain == demo->wind_gain)
        return DEMO_OK;
    audio_status_t status = audio_set_volume(MIXER_AMBIENCE, gain);
    if (status == AUDIO_OK) {
        demo->wind_gain = gain;
    }
    return demo_playback_status(status);
}

static demo_status_t demo_playback_status(audio_status_t status)
{
    if (status == AUDIO_ERR_DEVICE || status == AUDIO_ERR_STREAM || status == AUDIO_ERR_FULL)
        return DEMO_OK;
    return demo_from_audio(status);
}

static demo_status_t demo_still(demo_t *demo, const demo_slot_t *slot)
{
    scene_t *scene = demo->host.scene;
    physics_world_t *world = demo->host.physics;

    assert(slot != NULL);
    assert(!nn_is_none(slot->node));
    assert(!nn_is_none(slot->body));
    DEMO_TRY(demo_from_scene(scene_set_position(scene, slot->node, slot->spawn)));
    DEMO_TRY(demo_from_scene(scene_set_rotation(scene, slot->node, slot->rotation)));
    DEMO_TRY(demo_from_physics(physics_set_velocity(world, slot->body, vec_zero())));
    return demo_from_physics(physics_set_accel(world, slot->body, vec_zero()));
}

static demo_status_t demo_from_scene(scene_status_t status)
{
    if (status != SCENE_OK)
        return DEMO_ERR_SCENE;
    return DEMO_OK;
}

static demo_status_t demo_from_physics(physics_status_t status)
{
    if (status != PHYSICS_OK)
        return DEMO_ERR_PHYSICS;
    return DEMO_OK;
}

static demo_status_t demo_from_camera(camera_status_t status)
{
    if (status != CAMERA_OK)
        return DEMO_ERR_CAMERA;
    return DEMO_OK;
}

static demo_status_t demo_from_control(control_status_t status)
{
    if (status == CONTROL_ERR_PHYSICS)
        return DEMO_ERR_PHYSICS;
    if (status != CONTROL_OK)
        return DEMO_ERR_SCENE;
    return DEMO_OK;
}

static demo_status_t demo_init_dust(demo_t *demo)
{
    assert(demo != NULL);
    demo_look_t look = { .scale = vec_make(DEMO_DUST_SIZE_M, DEMO_DUST_SIZE_M, DEMO_DUST_SIZE_M),
                         .mesh = demo->crate_mesh, .texture = demo->rock_tex };
    for (size_t idx = 0; idx < PARTICLE_CAPACITY; idx++) {
        demo_status_t status = demo_add_drawn(demo, &demo->dust_nodes[idx], NN_NONE, look);
        if (status != DEMO_OK)
            return status;
    }
    return DEMO_OK;
}

static demo_status_t demo_emit_dust(demo_t *demo, vec3_t velocity, float dt_s)
{
    assert(demo != NULL);
    demo->dust_delay_s -= dt_s;
    if (demo->dust_delay_s > 0)
        return DEMO_OK;
    velocity.y = 0;
    if (vec_length(velocity) < DEMO_DUST_SPEED_MIN)
        return DEMO_OK;
    vec3_t position = vec_zero();
    DEMO_TRY(demo_from_scene(scene_position(demo->host.scene, &position, demo->player.node)));
    particle_t dust = { .position = vec_sub(position, vec_normalize(velocity)),
                        .velocity = vec_up(), .remaining_s = DEMO_DUST_LIFE_S };
    demo->dust_delay_s = DEMO_DUST_PERIOD_S;
    particle_status_t status = particle_emit(&demo->dust, dust);
    /* A full pool drops this cosmetic puff. */
    return status == PARTICLE_ERR_FULL ? DEMO_OK : demo_from_particle(status);
}

static demo_status_t demo_sync_dust(demo_t *demo)
{
    assert(demo != NULL);
    scene_t *scene = demo->host.scene;
    for (size_t idx = 0; idx < PARTICLE_CAPACITY; idx++) {
        particle_t particle = demo->dust.slots[idx];
        size_t node = demo->dust_nodes[idx];
        bool live = particle.remaining_s > 0;
        DEMO_TRY(demo_from_scene(scene_set_visible(scene, node, live)));
        if (live)
            DEMO_TRY(demo_from_scene(scene_set_position(scene, node, particle.position)));
    }
    return DEMO_OK;
}

static demo_status_t demo_reset_dust(demo_t *demo)
{
    assert(demo != NULL);
    demo->dust_delay_s = 0;
    particle_status_t status = particle_init(&demo->dust, vec_make(0, DEMO_DUST_GRAVITY, 0));
    if (status != PARTICLE_OK)
        return demo_from_particle(status);
    return demo_sync_dust(demo);
}

static demo_status_t demo_from_particle(particle_status_t status)
{
    if (status == PARTICLE_OK)
        return DEMO_OK;
    return status == PARTICLE_ERR_FULL ? DEMO_ERR_LIMIT : DEMO_ERR_ARG;
}

static demo_status_t demo_from_audio(audio_status_t status)
{
    if (status == AUDIO_OK)
        return DEMO_OK;
    return status == AUDIO_ERR_ARG ? DEMO_ERR_ARG : DEMO_ERR_IO;
}
