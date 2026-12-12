#ifndef ROVER_DEMO_H
#define ROVER_DEMO_H

#include "nn3d/audio.h"
#include "nn3d/camera.h"
#include "nn3d/control.h"
#include "nn3d/particle.h"
#include "nn3d/render.h"
#include "nn3d/skybox.h"
#include "nn3d/terrain.h"

#include "demo_actions.h"
#include "course.h"
#include "windsock.h"

typedef enum {
    DEMO_OK = 0,
    DEMO_ERR_ARG = -1,
    DEMO_ERR_IO = -2,
    DEMO_ERR_LIMIT = -3,
    DEMO_ERR_SCENE = -4,
    DEMO_ERR_PHYSICS = -5,
    DEMO_ERR_CAMERA = -6
} demo_status_t;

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
    const char *asset_root;
} demo_host_t;

/* The game owns these slots as a group. None is individually removed during play.
 * demo_rebuild discards every index before repopulating both graphs and reattaching the rig.
 * chase selects the follow camera.
 * show_colliders is the debug wireframe flag. */
typedef struct {
    demo_host_t host;
    audio_sound_t *switch_sound;
    course_t course;
    terrain_t terrain;
    skybox_t sky;
    mesh_t rover_mesh;
    mesh_t crate_mesh;
    mesh_t terrain_mesh;
    texture_t rover_tex;
    texture_t crate_tex;
    texture_t rock_tex;
    texture_t terrain_tex;
    size_t terrain_node;
    windsock_t windsock;
    nn_ref_t wind_nodes[WINDSOCK_BANDS];
    size_t camera_node;
    demo_slot_t player;
    demo_slot_t props[COURSE_MAX_PROPS];
    particle_emitter_t dust;
    size_t dust_nodes[PARTICLE_CAPACITY];
    float dust_delay_s;
    bool chase;
    bool show_colliders;
    bool filtered_shadows;
    float shadow_notice_s;
} demo_t;

/* Returns the lighting with the selected shadow filter. NULL selects the defaults. */
render_env_t demo_env(const demo_t *demo);

/* Loads assets and spawns the drive. Needs a current GL context.
 * Fails with DEMO_ERR_ARG when a host pointer is NULL.
 * Fails with DEMO_ERR_IO when a file or upload fails.
 * Fails with DEMO_ERR_LIMIT when a path does not fit.
 * Fails with DEMO_ERR_SCENE, DEMO_ERR_PHYSICS, or DEMO_ERR_CAMERA on a bad spawn.
 * A failure leaves the demo empty. */
demo_status_t demo_init(demo_t *demo, demo_host_t host);

/* Releases the assets owned by the demo. Safe on a zeroed demo. */
void demo_deinit(demo_t *demo);

/* Consumes this frame's input snapshot before the physics steps. */
demo_status_t demo_begin_frame(demo_t *demo);

/* Advances the simulation by dt_s. */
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

/* True while the camera is parented to the player. */
bool demo_is_chasing(const demo_t *demo);

/* True while collider lines should be drawn. */
bool demo_shows_colliders(const demo_t *demo);

#endif /* ROVER_DEMO_H */
