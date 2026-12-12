/* demo.c: loads the drive scene and steps the player, props, and chase camera. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "demo.h"
#include "nn3d/id.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/path.h"

static const float DEMO_SHADOW_NOTICE_S = 2.0f;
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
static const vec3_t DEMO_STRIPES[WINDSOCK_BANDS] = {
    { 3.8f, 0.85f, 0.18f }, { 3.1f, 3.2f, 3.4f }, { 3.8f, 0.85f, 0.18f }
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

static const render_env_t DEMO_ENV = {
    /* RGB of the generated sky horizon, expressed as normalized texture samples. */
    .fog_color = { 0.77647f, 0.85882f, 0.95294f },
    .clear_color = { 0.53f, 0.70f, 0.90f },
    .shadow = { .center = {0, 0, 8}, .radius_m = 32, .bias = 0.002f, .strength = 0.75f },
    .light_dir = { 0.35f, -1.0f, 0.20f }, /* Opposite sun in tools/gen_assets.py. */
    .ambient = 0.38f,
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

/* Rejects a host with a NULL pointer. Fails with DEMO_ERR_ARG. */
static demo_status_t demo_validate_host(demo_host_t host);

/* Initializes the borrowed camera and controller with the demo tuning. */
static demo_status_t demo_init_rig(demo_t *demo);

/* Loads every demo asset. Loaded assets stay in demo for demo_deinit. */
static demo_status_t demo_load(demo_t *demo);

/* Joins the asset root and a tail. Fails with DEMO_ERR_LIMIT. */
static demo_status_t demo_path(const demo_t *demo, char *buf, const char *tail);

/* Parses one OBJ file and uploads it into mesh. */
static demo_status_t demo_load_mesh(const demo_t *demo, mesh_t *mesh, const char *tail);

/* Uploads one image into texture. */
static demo_status_t demo_load_texture(const demo_t *demo, texture_t *texture, const char *tail);

/* Loads the heightfield, its colour, and its mesh. */
static demo_status_t demo_load_terrain(demo_t *demo);

/* Loads the six sky faces. */
static demo_status_t demo_load_sky(demo_t *demo);

/* Spawns the world after assets are loaded. */
static demo_status_t demo_build(demo_t *demo);

/* Spawns the terrain node at the origin. */
static demo_status_t demo_add_terrain(demo_t *demo);

/* Spawns one crate-mesh body from the prop table. */
static demo_status_t demo_add_prop(demo_t *demo, demo_slot_t *slot, course_prop_t prop);

/* Spawns the rover sphere. */
static demo_status_t demo_add_player(demo_t *demo);

/* Adds the roof mast to a live demo. Propagates scene allocation or setup failures. */
static demo_status_t demo_add_mast(demo_t *demo);

/* Attaches the striped cloth to the rover frame. Propagates scene setup failures. */
static demo_status_t demo_add_windsock(demo_t *demo);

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

/* Consumes the live demo's frame edges. Propagates audio, camera or reset failures. */
static demo_status_t demo_apply_edges(demo_t *demo);

/* Apply the motion preview only in chase mode. Enabling it or pressing jump adds trauma.
 * Return DEMO_ERR_CAMERA on a rejected cue. */
static demo_status_t demo_camera_motion(demo_t *demo);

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

render_env_t demo_env(const demo_t *demo)
{
    render_env_t env = DEMO_ENV;
    if (demo != NULL)
        env.shadow.filtered = demo->filtered_shadows;
    return env;
}

demo_status_t demo_init(demo_t *demo, demo_host_t host)
{
    if (demo == NULL)
        return DEMO_ERR_ARG;
    DEMO_TRY(demo_validate_host(host));
    memset(demo, 0, sizeof(*demo));
    demo->host = host;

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
                        .edges = demo->course.edges, .edge_count = demo->course.edge_count };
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
    mesh_deinit(&demo->rover_mesh);
    mesh_deinit(&demo->crate_mesh);
    mesh_deinit(&demo->terrain_mesh);
    texture_deinit(&demo->rover_tex);
    texture_deinit(&demo->crate_tex);
    texture_deinit(&demo->rock_tex);
    texture_deinit(&demo->terrain_tex);
    skybox_deinit(&demo->sky);
    terrain_deinit(&demo->terrain);
}

demo_status_t demo_begin_frame(demo_t *demo)
{
    if (demo == NULL || demo->host.input == NULL)
        return DEMO_ERR_ARG;
    DEMO_TRY(demo_apply_edges(demo));
    if (demo->chase) {
        float look_y = input_axis(demo->host.input, DEMO_ACTION_LOOK_Y);

        DEMO_TRY(demo_from_camera(camera_add_boom(demo->host.camera, look_y)));
    }
    DEMO_TRY(demo_from_control(control_look(demo->host.control)));
    DEMO_TRY(demo_from_control(control_latch(demo->host.control)));
    scene_update(demo->host.scene);
    return DEMO_OK;
}

demo_status_t demo_substep(demo_t *demo, float dt_s)
{
    if (demo == NULL || dt_s <= 0.0f)
        return DEMO_ERR_ARG;
    DEMO_TRY(demo_from_control(control_drive(demo->host.control, dt_s)));
    DEMO_TRY(demo_from_physics(physics_step(demo->host.physics, &demo->terrain, dt_s)));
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
    demo->shadow_notice_s = fmaxf(0, demo->shadow_notice_s - elapsed_s);
    scene_update(demo->host.scene);
    return DEMO_OK;
}

demo_status_t demo_rebuild(demo_t *demo)
{
    if (demo == NULL)
        return DEMO_ERR_ARG;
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
    DEMO_TRY(demo_to_chase(demo));
    DEMO_TRY(demo_reset_dust(demo));
    DEMO_TRY(demo_still(demo, &demo->player));
    demo->windsock = (windsock_t){0};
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
        .tuning = DEMO_CONTROL_TUNING
    };

    DEMO_TRY(demo_from_camera(camera_init(demo->host.camera, DEMO_CAMERA)));
    return demo_from_control(control_init(demo->host.control, control));
}

static demo_status_t demo_load(demo_t *demo)
{
    char sound_path[PATH_BYTES] = {0};
    demo_status_t joined = demo_path(demo, sound_path, "switch.wav");
    if (joined != DEMO_OK)
        return joined;
    audio_status_t loaded = audio_sound_create(&demo->switch_sound, sound_path);
    if (loaded != AUDIO_OK)
        return demo_from_audio(loaded);
    DEMO_TRY(demo_load_mesh(demo, &demo->rover_mesh, "meshes/rover.obj"));
    DEMO_TRY(demo_load_mesh(demo, &demo->crate_mesh, "meshes/crate.obj"));
    DEMO_TRY(demo_load_texture(demo, &demo->rover_tex, "textures/rover.bmp"));
    DEMO_TRY(demo_load_texture(demo, &demo->crate_tex, "textures/crate.bmp"));
    DEMO_TRY(demo_load_texture(demo, &demo->rock_tex, "textures/rock.bmp"));
    DEMO_TRY(demo_load_terrain(demo));
    return demo_load_sky(demo);
}

static demo_status_t demo_path(const demo_t *demo, char *buf, const char *tail)
{
    if (path_join(buf, (size_t)PATH_BYTES, demo->host.asset_root, tail) != PATH_OK)
        return DEMO_ERR_LIMIT;
    return DEMO_OK;
}

static demo_status_t demo_load_mesh(const demo_t *demo, mesh_t *mesh, const char *tail)
{
    char path[PATH_BYTES];
    mesh_cpu_t cpu;

    DEMO_TRY(demo_path(demo, path, tail));
    if (mesh_cpu_parse_obj(&cpu, path) != MESH_OK)
        return DEMO_ERR_IO;

    mesh_status_t uploaded = mesh_upload(mesh, &cpu);
    mesh_cpu_deinit(&cpu);
    if (uploaded != MESH_OK)
        return DEMO_ERR_IO;
    assert(mesh_is_live(*mesh));
    return DEMO_OK;
}

static demo_status_t demo_load_texture(const demo_t *demo, texture_t *texture, const char *tail)
{
    char path[PATH_BYTES];

    DEMO_TRY(demo_path(demo, path, tail));
    if (texture_load_2d(texture, path) != TEXTURE_OK)
        return DEMO_ERR_IO;
    assert(texture_is_live(*texture));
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
    DEMO_TRY(demo_load_texture(demo, &demo->terrain_tex, "textures/terrain_color.bmp"));
    if (terrain_build_mesh(&demo->terrain, &cpu) != TERRAIN_OK)
        return DEMO_ERR_IO;

    mesh_status_t uploaded = mesh_upload(&demo->terrain_mesh, &cpu);
    mesh_cpu_deinit(&cpu);
    if (uploaded != MESH_OK)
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
    for (size_t idx = 0; idx < demo->course.prop_count; idx++)
        DEMO_TRY(demo_add_prop(demo, &demo->props[idx], demo->course.props[idx]));
    DEMO_TRY(demo_add_player(demo));
    DEMO_TRY(demo_init_dust(demo));
    DEMO_TRY(demo_add_mast(demo));
    DEMO_TRY(demo_add_windsock(demo));
    DEMO_TRY(demo_from_scene(scene_add(scene, &demo->camera_node, NN_NONE)));
    return demo_reset(demo);
}

static demo_status_t demo_add_terrain(demo_t *demo)
{
    demo_look_t look = {
        .scale = vec_make(1.0f, 1.0f, 1.0f),
        .mesh = demo->terrain_mesh,
        .texture = demo->terrain_tex
    };

    return demo_add_drawn(demo, &demo->terrain_node, NN_NONE, look);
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
    demo_look_t look = {
        .scale = vec_make(1.0f, 1.0f, 1.0f),
        .mesh = demo->rover_mesh,
        .texture = demo->rover_tex
    };

    DEMO_TRY(demo_add_drawn(demo, &player->node, NN_NONE, look));

    physics_desc_t desc = {
        .node = player->node,
        .shape = PHYSICS_SHAPE_SPHERE,
        .radius_m = DEMO_PLAYER_RADIUS_M,
        .inverse_mass = DEMO_UNIT_MASS,
        .friction = DEMO_FRICTION,
        .max_horizontal_mps = DEMO_MAX_SPEED_MPS
    };
    DEMO_TRY(demo_from_physics(physics_add(demo->host.physics, &player->body, desc)));
    player->rotation = demo->course.player_rotation;
    player->spawn = demo_rest(demo, demo->course.player_x, demo->course.player_z,
                              DEMO_PLAYER_RADIUS_M);
    return demo_from_scene(scene_set_position(demo->host.scene, player->node, player->spawn));
}

static demo_status_t demo_add_mast(demo_t *demo)
{
    assert(demo != NULL);
    float height = DEMO_MAST_TIP.y - DEMO_ROOF_Y;
    demo_look_t look = {
        .scale = vec_make(DEMO_MAST_WIDTH_M, height, DEMO_MAST_WIDTH_M),
        .mesh = demo->crate_mesh,
        .texture = demo->rock_tex
    };
    size_t mast = NN_NONE;
    DEMO_TRY(demo_add_drawn(demo, &mast, demo->player.node, look));
    vec3_t centre = DEMO_MAST_TIP;
    centre.y -= height * DEMO_HALF;
    return demo_from_scene(scene_set_position(demo->host.scene, mast, centre));
}

static demo_status_t demo_add_windsock(demo_t *demo)
{
    assert(demo != NULL);
    scene_t *scene = demo->host.scene;
    demo_look_t look = {
        .scale = vec_make(1, 1, 1),
        .mesh = demo->crate_mesh,
        .texture = demo->rock_tex
    };
    /* Siblings share the rover frame without inheriting the pole's nonuniform scale. */
    for (size_t i = 0; i < WINDSOCK_BANDS; i++) {
        size_t node = NN_NONE;
        DEMO_TRY(demo_add_drawn(demo, &node, demo->player.node, look));
        scene_material_t cloth = DEMO_OUTDOOR;
        cloth.tint = DEMO_STRIPES[i];
        DEMO_TRY(demo_from_scene(scene_set_material(scene, node, cloth)));
        DEMO_TRY(demo_from_scene(scene_capture_ref(scene, &demo->wind_nodes[i], node)));
    }
    return DEMO_OK;
}

static demo_status_t demo_step_windsock(demo_t *demo, vec3_t velocity, float dt_s)
{
    assert(demo != NULL && dt_s > 0);
    /* The air is still in world space. Project its relative velocity onto the rover axes. */
    mat4_t world = mat_identity();
    DEMO_TRY(demo_from_scene(scene_world(demo->host.scene, &world, demo->player.node)));
    vec3_t wind = vec_make(-vec_dot(velocity, mat_right(world)),
                           -vec_dot(velocity, mat_up_axis(world)),
                            vec_dot(velocity, mat_forward(world)));
    demo->windsock = windsock_step(demo->windsock, wind, dt_s);
    return demo_sync_windsock(demo);
}

static demo_status_t demo_sync_windsock(demo_t *demo)
{
    assert(demo != NULL);
    windsock_pose_t pose = windsock_pose(demo->windsock, DEMO_MAST_TIP);
    scene_t *scene = demo->host.scene;
    for (size_t i = 0; i < WINDSOCK_BANDS; i++) {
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

static demo_status_t demo_apply_edges(demo_t *demo)
{
    assert(demo != NULL && demo->host.input != NULL);
    const input_t *in = demo->host.input;

    bool toggle = input_is_pressed(in, DEMO_ACTION_TOGGLE);
    if (toggle) {
        /* A missing playback device must leave camera switching available. */
        audio_status_t status = audio_sound_play(demo->switch_sound);
        if (status != AUDIO_ERR_DEVICE)
            DEMO_TRY(demo_from_audio(status));
        DEMO_TRY(demo_set_chase(demo, !demo->chase));
    }
    if (input_is_pressed(in, DEMO_ACTION_RESET))
        return demo_reset(demo);
    if (input_is_pressed(in, DEMO_ACTION_SHADOWS)) {
        demo->filtered_shadows = !demo->filtered_shadows;
        demo->shadow_notice_s = DEMO_SHADOW_NOTICE_S;
    }
    if (input_is_pressed(in, DEMO_ACTION_DEBUG))
        demo->show_colliders = !demo->show_colliders;
    if (input_is_pressed(in, DEMO_ACTION_GUST)) {
        demo->windsock = windsock_gust(demo->windsock);
        demo->shadow_notice_s = 0;
    }
    return demo_camera_motion(demo);
}

static demo_status_t demo_camera_motion(demo_t *demo)
{
    assert(demo && demo->host.input && demo->host.camera);
    if (!demo->chase)
        return DEMO_OK;
    camera_t *camera = demo->host.camera;
    const input_t *input = demo->host.input;
    bool toggle = input_is_pressed(input, DEMO_ACTION_MOTION);
    if (toggle) {
        bool enabled = camera->cfg.motion.motion_scale > 0;
        camera->cfg.motion = enabled ? (camera_motion_cfg_t){0} : DEMO_MOTION;
        if (!enabled)
            camera->cfg.motion.full_speed_mps = DEMO_MAX_SPEED_MPS;
    }
    bool shake = toggle || input_is_pressed(input, DEMO_ACTION_JUMP);
    if (camera->cfg.motion.motion_scale > 0 && shake)
        return demo_from_camera(camera_add_trauma(camera, 1));
    return DEMO_OK;
}

static demo_status_t demo_to_chase(demo_t *demo)
{
    demo_slot_t player = demo->player;

    DEMO_TRY(demo_from_control(control_attach(demo->host.control, player.node, player.body,
                                              CONTROL_DRIVE_PHYSICS)));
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
