#ifndef ROVER_DEMO_H
#define ROVER_DEMO_H

#include "nn3d/audio.h"
#include "nn3d/camera.h"
#include "nn3d/control.h"
#include "nn3d/gltf.h"
#include "nn3d/particle.h"
#include "nn3d/render.h"
#include "nn3d/skybox.h"
#include "nn3d/terrain.h"
#include "nn3d/wheel.h"
#include "nn3d/windsock.h"

#include "demo_actions.h"
#include "course.h"
#include "pennant.h"

typedef enum {
    DEMO_OK = 0,
    DEMO_ERR_ARG = -1,
    DEMO_ERR_IO = -2,
    DEMO_ERR_LIMIT = -3,
    DEMO_ERR_SCENE = -4,
    DEMO_ERR_PHYSICS = -5,
    DEMO_ERR_CAMERA = -6
} demo_status_t;

/* F7 compares the two tone curves at the same exposure. */
typedef enum {
    DEMO_OUTPUT_NEUTRAL = 0,
    DEMO_OUTPUT_DOUBLE,
    DEMO_OUTPUT_ACES,
    DEMO_OUTPUT_AGX,
    DEMO_OUTPUT_BRIGHT,
    DEMO_OUTPUT_RGBA8,
    DEMO_OUTPUT_COUNT
} demo_output_t;

/* F8 isolates the engine effect, then adds a game stage after tone mapping. */
typedef enum {
    DEMO_BLOOM_OFF = 0,
    DEMO_BLOOM_ON,
    DEMO_BLOOM_VIGNETTE,
    DEMO_BLOOM_PROFILE,
    DEMO_BLOOM_COUNT
} demo_bloom_t;

/* F9 isolates one geometry, display or texture filter at a time. */
typedef enum {
    DEMO_FILTER_OFF = 0,
    DEMO_FILTER_MSAA,
    DEMO_FILTER_FXAA,
    DEMO_FILTER_TERRAIN,
    DEMO_FILTER_COUNT
} demo_filter_t;

/* All-zero settings disable every filter. Labels borrow static storage. */
typedef struct {
    uint8_t samples;
    bool fxaa;
    float anisotropy;
    const char *label;
    const char *unavailable;
} demo_filter_preset_t;

/* A NULL label hides the readout in the neutral view. Other labels have static storage. */
typedef struct {
    const char *label;
    float exposure;
    render_tone_t tone;
    float light_scale;
    bool force_rgba8;
} demo_preset_t;

/* Shadow coverage cycles independently of the F3 filter selection. */
typedef enum {
    DEMO_SHADOW_FIXED = 0,
    DEMO_SHADOW_FITTED,
    DEMO_SHADOW_TINT,
    DEMO_SHADOW_COUNT
} demo_shadow_mode_t;

/* One simulated prop. spawn is the reset pose. */
typedef struct {
    size_t node;
    size_t body;
    vec3_t spawn;
    quat_t rotation;
} demo_slot_t;

/* Borrowed contexts. The demo does not own them. scene and physics are
 * initialized. The demo configures input from the course. camera and control are
 * storage the demo initializes with its own tuning. asset_root is the
 * directory holding meshes/ and textures/. Every pointer, asset_root
 * included, must stay valid until demo_deinit. */
typedef struct {
    scene_t *scene;
    physics_world_t *physics;
    camera_t *camera;
    control_t *control;
    input_t *input;
    bool multiplayer; /* Reserve the solo dust slots for the remote truck. */
    bool meshlets; /* Partition the static terrain for camera culling. */
    const char *asset_root;
    bool camera_motion; /* Use the optional chase preset on setup and rebuild. */
    bool planar;
    bool hybrid_reflections;
    planar_preset_t planar_preset;
    scene_grain_t grain;
} demo_host_t;

enum { DEMO_WINDSOCK_BANDS = 3 };

/* The game owns these slots as a group. None is individually removed during play.
 * demo_rebuild discards every index before repopulating both graphs and reattaching the rig.
 * chase selects the follow camera.
 * show_colliders is the debug wireframe flag. */
typedef struct {
    demo_host_t host;
    audio_sound_t *switch_sound;
    audio_sound_t *breeze;
    audio_sound_t *gust;
    uint64_t flutter_voice; /* Zero until a wind preview attaches a loop to the cloth. */
    float wind_gain;
    course_t course;
    terrain_t terrain;
    skybox_t sky;
    render_env_t linear_env; /* Decoded once, before applying per-frame display presets. */
    gltf_asset_t *marker;
    gltf_gpu_t *marker_gpu;
    gltf_asset_t *truck;
    gltf_gpu_t *truck_gpu;
    wheel_rig_t rig;
    wheel_motion_t wheels;
    scene_material_t steel; /* Borrowed from the truck upload. */
    mesh_t crate_mesh;
    mesh_t crate_trim;
    mesh_t crate_fine;
    mesh_cpu_t staged_trim; /* Optional detail, released on upload or shutdown. */
    mesh_cpu_t staged_fine;
    mesh_t terrain_mesh;
    texture_t crate_tex;
    texture_t crate_slats;
    texture_t rock_tex;
    texture_t terrain_tex;
    size_t terrain_node;
    planar_surface_t mirror;
    pennant_t pennant;
    windsock_t windsock;
    nn_ref_t wind_nodes[DEMO_WINDSOCK_BANDS];
    size_t camera_node;
    demo_slot_t player;
    demo_slot_t props[COURSE_MAX_PROPS];
    particle_emitter_t dust;
    size_t dust_nodes[PARTICLE_CAPACITY];
    float dust_delay_s;
    bool chase;
    bool show_colliders;
    bool show_queue;
    bool show_grass;
    bool wet_track;
    float grass_time_s;
    bool filtered_shadows;
    demo_shadow_mode_t shadow_mode;
    bool cascade_notice;
    float shadow_notice_s;
    demo_output_t output;
    demo_bloom_t bloom;
    demo_filter_t filter;
    bool anisotropic;
    bool metal;
    bool lights;
    bool daylight_active;
    float sky_hour;
} demo_t;

/* Shared by the local simulation and the two predicted drivers. */
extern const control_vehicle_cfg_t DEMO_TRUCK_DRIVE;

/* Look up one F7 mode. Unknown selectors use the neutral preset. */
demo_preset_t demo_preset(demo_output_t output);

/* Return the selected lighting, shadow and output settings, or the defaults for NULL. */
render_env_t demo_env(const demo_t *demo);

/* Return the F9 preset, falling back to the unfiltered view for unknown modes. */
demo_filter_preset_t demo_select_filter(demo_filter_t mode);

/* Loads assets and spawns the drive. Needs a current GL context.
 * Fails with DEMO_ERR_ARG when a host pointer is NULL.
 * Fails with DEMO_ERR_IO when a file or upload fails.
 * Fails with DEMO_ERR_LIMIT when a path does not fit.
 * Fails with DEMO_ERR_SCENE, DEMO_ERR_PHYSICS, or DEMO_ERR_CAMERA on a bad spawn.
 * A failure leaves the demo empty. */
demo_status_t demo_init(demo_t *demo, demo_host_t host);

/* Releases the assets owned by the demo. Safe on a zeroed demo. */
void demo_deinit(demo_t *demo);

/* Decode static preview meshes before play without touching the GPU. The demo
 * owns partial results until upload or shutdown. Same errors as demo_load_detail. */
demo_status_t demo_stage_detail(demo_t *demo, bool fine);

/* Loads the preview meshes and cutout texture once. A thin package omits the finest mesh.
 * In streaming mode load just the slats. The stream owns its own pages.
 * An initialized demo owns all uploads until demo_deinit, including on load errors.
 * Fails with DEMO_ERR_ARG for missing state, DEMO_ERR_IO or DEMO_ERR_LIMIT for assets. */
demo_status_t demo_load_detail(demo_t *demo, bool fine, bool stream);

/* Place a separate truck under a new root in the borrowed scene. All pointers are
 * required. The caller discards the scene on a slot, model or wheel binding error. */
demo_status_t demo_add_truck(const demo_t *demo, wheel_rig_t *rig, size_t *node);

/* Fit the player's wheels using actual travel in the supplied simulation. All pointers
 * are required. A scene, terrain or physics error leaves the motion unchanged. */
demo_status_t demo_sync_wheels(const demo_t *demo, wheel_motion_t *wheels,
                               const control_t *control, vec3_t before);

/* Consumes this frame's input snapshot before the physics steps. */
demo_status_t demo_begin_frame(demo_t *demo, float frame_s);

/* Advance solo play by dt_s. A two-driver session uses its own fixed step. */
demo_status_t demo_substep(demo_t *demo, float dt_s);

/* Places the chase camera after the last substep using elapsed_s seconds of frame time. */
demo_status_t demo_finish_frame(demo_t *demo, float elapsed_s);

/* Used by the scripted self-test to rebuild the graphs with the uploaded assets still live.
 * Requires an initialized demo. Reports the same spawn failures as demo_init. */
demo_status_t demo_rebuild(demo_t *demo);

/* Restores the chase-camera spawn. */
demo_status_t demo_reset(demo_t *demo);

/* Select the camera and its controls on an initialized demo, without an audio cue. */
demo_status_t demo_set_chase(demo_t *demo, bool chase);

/* Change the player's finish. A failed assignment preserves the previous HUD state. */
demo_status_t demo_set_metal(demo_t *demo, bool enabled);

/* True while the camera is parented to the player. */
bool demo_is_chasing(const demo_t *demo);

/* True while collider lines should be drawn. */
bool demo_shows_colliders(const demo_t *demo);

#endif /* ROVER_DEMO_H */
