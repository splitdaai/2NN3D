/* test_camera.c: chase attach, free detach, boom limits, and lens checks. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/camera.h"
#include "nn3d/replay.h"
#include "test.h"

static const float CAMERA_TEST_DISTANCE_M = 5.0f;
static const float CAMERA_TEST_HEIGHT_M = 2.0f;
static const float CAMERA_TEST_BOOM_MAX_RAD = 1.0f;
static const float CAMERA_TEST_BOOM_PER_PX = 0.01f;
static const float CAMERA_TEST_BIG_PX = 10000.0f;

static const float CAMERA_TEST_TARGET_MPS = 8.0f;
static const float CAMERA_TEST_STEP_S = 1.0f / 60.0f;
static const float CAMERA_TEST_EARLY_ALPHA = 0.05f;
static const float CAMERA_TEST_MIDPOINT = 0.5f;
static const vec3_t CAMERA_TEST_DIAGONAL_TARGET = {0.5f, 1.5f, 0};

static const camera_motion_cfg_t CAMERA_TEST_MOTION = {
    .motion_scale = 1, .decay_s = 1, .shake_hz = 9, .shake_rad = 0.2f, .shake_m = 0.15f,
    .seed = 42, .lead_s = 0.5f, .lead_max_m = 3, .lead_hz = 3, .follow_hz = 2,
    .speed_fov_rad = 0.4f, .full_speed_mps = 8, .fov_half_life_s = 0.5f
};

static const camera_cfg_t CAMERA_TEST_CFG = {
    .lens = { .fov_y_rad = 1.0f, .near_m = 0.1f, .far_m = 100.0f },
    .chase = {
        .distance_m = 5.0f,
        .height_m = 2.0f,
        .look_height_m = 0.0f,
        .boom_min_rad = 0.0f,
        .boom_max_rad = 1.0f,
        .clearance_m = 0.12f,
        .min_length_m = 0.65f,
        .terrain_samples = 128,
        .extension_s = 1,
        .boom_per_px = 0.01f
    }
};

/* Owns a scene with one removable box between a target and its nominal eye. */
typedef struct {
    scene_t scene;
    physics_world_t world;
    camera_t camera;
    size_t prop;
    size_t eye;
    size_t body;
    physics_desc_t box;
} camera_test_rig_t;

/* Places the target, eye and box. Returns false if any setup call fails. */
static bool test_camera_build_rig(camera_test_rig_t *rig);

/* Checks that a newly encountered wall can shorten the boom below its overlap fallback. */
static void test_camera_near_wall(void);

/* The displayed eye must stop at the displayed wall when the target moves away. */
static void test_camera_interpolated_wall(float wall_motion_m);

/* A raised mesh diagonal obstructs the boom above the bilinear surface. */
static void test_camera_diagonal(void);

/* A shortened eye can be under the mesh between two full-boom samples. */
static void test_camera_partial_boom(void);

/* A chase camera sits on the boom behind its target and survives detach. */
static void test_camera_chase(void);

/* The boom stays inside the configured limits. */
static void test_camera_boom_limits(void);

/* Bad lenses, limits, and pointers are rejected. */
static void test_camera_errors(void);

/* A rise between the target and the nominal eye shortens the boom. */
static void test_camera_ridge(void);

/* A prop blocks the boom until removed. The target never blocks its own camera. */
static void test_camera_obstacles(void);

/* Terrain inside the body fallback distance still stops the eye, including a buried target. */
static void test_camera_near_ground(void);

/* A sensor can report an overlap but must never shorten the camera boom. */
static void test_camera_trigger(void);

/* Replacing either member of a camera binding leaves the new node untouched. */
static void test_camera_stale_binding(void);

/* Measures the actual local pose during recovery after removing a blocking body. */
static void test_camera_extension(camera_test_rig_t *rig, size_t frames);

/* Samples the same simulation with its chase camera at two points in frame-time recovery. */
static void test_camera_replay_hash(camera_test_rig_t *rig);

/* Keep one heap-backed rig for the timed cases. Each case runs test_camera_build_rig
 * before use. Two inlined scene and physics rigs can exceed a 64 KiB WebAssembly stack. */
static void test_camera_timed_cases(void);

/* Reject invalid motion settings and non-finite trauma before sampling. */
static void test_camera_motion_errors(void);

/* Trauma decays once per frame. The pose is rebuilt from the unshaken boom. */
static void test_camera_shake(camera_test_rig_t *rig);

/* Runs one second of motion and returns the resulting displayed pose and projection. */
static void test_camera_motion(camera_test_rig_t *rig, mat4_t *pose,
                               mat4_t *lens, size_t frames);

/* An obstacle beside the eye must block translation even when the nominal boom is clear. */
static void test_camera_shake_wall(camera_test_rig_t *rig);

/* A corner can obstruct the final sightline without touching the eye or the nominal arm. */
static void test_camera_shake_corner(camera_test_rig_t *rig);

/* A retracted arm still allows movement away from a nearby wall. */
static void test_camera_shake_contact(camera_test_rig_t *rig);

/* A small turn through wall contact must not toggle the whole shake offset. */
static void test_camera_shake_turn(camera_test_rig_t *rig);

/* Compare one second of camera movement at 60, 120 and 240 Hz. */
static void test_camera_rates(camera_test_rig_t *rig);

/* A 60 Hz actor still drives the lens and lead between simulation steps. */
static void test_camera_fixed_target(camera_test_rig_t *rig);

/* Muting noise still consumes trauma. Detaching preserves the displayed roll. */
static void test_camera_transition(camera_test_rig_t *rig);

/* A paused reset discards motion that occurred while its filters were off. */
static void test_camera_reset(camera_test_rig_t *rig);

/* Checks the quadratic bound and records nonzero angular and lateral motion. */
static void test_camera_shake_sample(bool *rotated, bool *shifted, camera_motion_t motion,
                                     size_t index);

/* Checks the immediate endpoints, untouched simulation and untimed refresh. */
static void test_camera_refresh(camera_test_rig_t *rig, const nn_ref_t *nodes, uint64_t before);

/* Returns the eye at a fresh wall contact with maximum trauma. */
static vec3_t test_camera_wall_eye(camera_test_rig_t *rig, vec3_t box);

/* Checks one near-wall pose while the shake points away from the wall. */
static void test_camera_wall_contact(camera_test_rig_t *rig, float wall_z);

/* Checks one small yaw increment with constant trauma. */
static float test_camera_turn_step(camera_test_rig_t *rig, float yaw_rad);

/* Advances the target for a second and checks the parent link during the jump. */
static void test_camera_climb(camera_test_rig_t *rig, size_t frames);

/* Checks that disabling motion leaves the lead clamped through a reversal. */
static void test_camera_reverse(camera_test_rig_t *rig, size_t frames);

/* Fits the shaken eye to a sliding obstacle without advancing the camera. */
static void test_camera_display(camera_test_rig_t *rig, scene_t *view);

/* Uses a second graph outside the WebAssembly test stack for rendering. */
static void test_camera_display_motion(camera_test_rig_t *rig);

void test_camera_run(void)
{
    test_camera_timed_cases();
    test_camera_near_wall();
    test_camera_interpolated_wall(0);
    test_camera_interpolated_wall(1);
    test_camera_diagonal();
    test_camera_partial_boom();
    test_camera_near_ground();
    test_camera_stale_binding();
    test_camera_chase();
    test_camera_boom_limits();
    test_camera_errors();
    test_camera_ridge();
    test_camera_obstacles();
    test_camera_trigger();
}

static void test_camera_chase(void)
{
    scene_t scene;
    camera_t camera;
    size_t target = 0;
    size_t node = 0;
    vec3_t at = vec_make(1.0f, 0.0f, 1.0f);
    vec3_t behind = vec_make(1.0f, CAMERA_TEST_HEIGHT_M, 1.0f + CAMERA_TEST_DISTANCE_M);
    vec3_t world = vec_zero();

    if (!test_check(scene_init(&scene) == SCENE_OK, "camera scene"))
        return;
    if (!test_check(camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK, "camera init"))
        return;
    if (!test_check(test_add_root(&scene, &target, at), "camera target"))
        return;
    if (!test_check(scene_add(&scene, &node, NN_NONE) == SCENE_OK, "camera node"))
        return;
    test_check(camera_attach(&camera, &scene, node, target) == CAMERA_OK, "camera attach");
    scene_update(&scene);
    test_check(scene_world_position(&scene, &world, node) == SCENE_OK, "chase world");
    test_check(test_near_vec(world, behind), "chase camera sits on the boom");
    test_check(camera_detach(&camera, &scene) == CAMERA_OK, "camera detach");
    scene_update(&scene);
    test_check(scene_world_position(&scene, &world, node) == SCENE_OK, "free world");
    test_check(test_near_vec(world, behind), "detach keeps the world position");
    test_check(nn_ref_is_none(camera.follow), "detached camera follows nothing");
}

static void test_camera_boom_limits(void)
{
    camera_t camera;

    if (!test_check(camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK, "camera init"))
        return;
    test_check(camera_add_boom(&camera, 1.0f) == CAMERA_OK, "add boom");
    test_check(test_near(camera.boom_rad, CAMERA_TEST_BOOM_PER_PX), "boom follows pixels");
    camera_add_boom(&camera, CAMERA_TEST_BIG_PX);
    test_check(test_near(camera.boom_rad, CAMERA_TEST_BOOM_MAX_RAD), "boom stops at max");
    camera_add_boom(&camera, -CAMERA_TEST_BIG_PX);
    test_check(test_near(camera.boom_rad, 0.0f), "boom stops at min");
}

static void test_camera_errors(void)
{
    scene_t scene;
    camera_t camera;
    camera_cfg_t bad = CAMERA_TEST_CFG;
    mat4_t out = mat_identity();

    bad.lens.far_m = bad.lens.near_m;
    test_check(camera_init(&camera, bad) == CAMERA_ERR_ARG, "far must exceed near");
    bad = CAMERA_TEST_CFG;
    bad.chase.boom_min_rad = bad.chase.boom_max_rad + 1.0f;
    test_check(camera_init(&camera, bad) == CAMERA_ERR_ARG, "boom limits must be ordered");
    test_check(camera_init(NULL, CAMERA_TEST_CFG) == CAMERA_ERR_ARG, "init null");
    if (!test_check(camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK, "camera init"))
        return;
    if (!test_check(scene_init(&scene) == SCENE_OK, "camera scene"))
        return;
    test_check(camera_update(&camera, &scene) == CAMERA_ERR_ARG, "update before attach");
    test_check(camera_detach(&camera, &scene) == CAMERA_ERR_ARG, "detach before attach");
    test_check(camera_projection(&camera, &out, 0.0f) != CAMERA_OK, "zero aspect rejected");
}

static void test_camera_ridge(void)
{
    enum { GRID = 9, RIDGE = 6 };
    scene_t scene = {0};
    camera_t camera = {0};
    size_t root = 0;
    size_t eye = 0;
    if (!test_check(test_add_root(&scene, &root, vec_up()) &&
                    scene_add(&scene, &eye, root) == SCENE_OK &&
                    camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK &&
                    camera_attach(&camera, &scene, eye, root) == CAMERA_OK, "ridge camera"))
        return;
    scene_update(&scene);
    float heights[GRID * GRID] = {0};
    for (size_t x = 0; x < GRID; x++)
        heights[RIDGE * GRID + x] = 4;
    terrain_t terrain = { .height_m = heights, .grid = GRID, .cell_m = 1 };
    test_check(camera_update_obstructed(&camera, &scene, &terrain, NULL) == CAMERA_OK,
               "probe ridge");
    scene_update(&scene);
    vec3_t position = mat_translation(scene.nodes[eye].world);
    float ground = 0;
    test_check(terrain_height(&terrain, &ground, position.x, position.z) == TERRAIN_OK,
               "sample at shortened eye");
    test_check(position.z > 0 && position.z < 2 && position.y > ground, "above near side of rise");
}

static void test_camera_obstacles(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    camera_t camera = {0};
    size_t root = 0;
    size_t eye = 0;
    size_t prop = 0;
    if (!test_check(test_add_root(&scene, &root, vec_zero()) &&
                    scene_add(&scene, &eye, root) == SCENE_OK &&
                    test_add_root(&scene, &prop, vec_make(0, 1, 2)) &&
                    camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK &&
                    camera_attach(&camera, &scene, eye, root) == CAMERA_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK, "prop camera"))
        return;
    scene_update(&scene);
    size_t body = NN_NONE;
    physics_desc_t target = { .node = root, .shape = PHYSICS_SHAPE_SPHERE, .radius_m = 2 };
    test_check(physics_add(&world, &body, target) == PHYSICS_OK, "attach target collider");
    physics_desc_t obstacle = { .node = prop, .shape = PHYSICS_SHAPE_AABB, .half_m = {1, 1, 1} };
    test_check(physics_add(&world, &body, obstacle) == PHYSICS_OK, "add boom obstacle");
    test_check(camera_update_obstructed(&camera, &scene, NULL, &world) == CAMERA_OK, "blocked");
    scene_update(&scene);
    float shortened = mat_translation(scene.nodes[eye].world).z;
    test_check(shortened > 0 && shortened < 1, "eye stays in front of prop");
    test_check(physics_remove(&world, body) == PHYSICS_OK, "remove boom obstacle");
    test_check(camera_update_obstructed(&camera, &scene, NULL, &world) == CAMERA_OK, "clear");
    scene_update(&scene);
    test_check(test_near(mat_translation(scene.nodes[eye].world).z, CAMERA_TEST_DISTANCE_M),
               "full extension ignores target collider");
    obstacle.shape = PHYSICS_SHAPE_SPHERE;
    obstacle.radius_m = 0.5f;
    test_check(physics_add(&world, &body, obstacle) == PHYSICS_OK, "add sphere obstacle");
    test_check(camera_update_obstructed(&camera, &scene, NULL, &world) == CAMERA_OK, "sphere hit");
    scene_update(&scene);
    float sphere_z = mat_translation(scene.nodes[eye].world).z;
    test_check(sphere_z > shortened && sphere_z < 2, "sphere contact shortens boom");
    scene_set_position(&scene, prop, vec_zero());
    scene_update(&scene);
    camera_status_t inside = camera_update_obstructed(&camera, &scene, NULL, &world);
    test_check(inside == CAMERA_OK, "inside sphere");
    scene_update(&scene);
    vec3_t offset = mat_translation(scene.nodes[eye].world);
    test_check(test_near(vec_length(offset), CAMERA_TEST_CFG.chase.min_length_m),
               "overlapping obstacle preserves minimum eye distance");
}

static bool test_camera_build_rig(camera_test_rig_t *rig)
{
    assert(rig != NULL);
    size_t root = NN_NONE;
    if (scene_init(&rig->scene) != SCENE_OK ||
        !test_add_root(&rig->scene, &root, vec_zero()) ||
        scene_add(&rig->scene, &rig->eye, root) != SCENE_OK ||
        !test_add_root(&rig->scene, &rig->prop, vec_make(0, 1, 2)) ||
        camera_init(&rig->camera, CAMERA_TEST_CFG) != CAMERA_OK ||
        camera_attach(&rig->camera, &rig->scene, rig->eye, root) != CAMERA_OK ||
        physics_init(&rig->world, &rig->scene) != PHYSICS_OK)
        return false;
    rig->box = (physics_desc_t){
        .node = rig->prop, .shape = PHYSICS_SHAPE_AABB, .half_m = {1, 1, 1}
    };
    scene_update(&rig->scene);
    return physics_add(&rig->world, &rig->body, rig->box) == PHYSICS_OK;
}

static void test_camera_extension(camera_test_rig_t *rig, size_t frames)
{
    if (!test_check(test_camera_build_rig(rig), "extension setup"))
        return;
    camera_obstacles_t obstacles = { .world = &rig->world };
    camera_status_t status = camera_step_chase(&rig->camera, &rig->scene, obstacles, 0);
    if (!test_check(status == CAMERA_OK, "new obstruction pulls the camera in at zero time"))
        return;
    float start = mat_translation(rig->scene.nodes[rig->eye].local).z;
    test_check(start > 0 && start < 1, "boom is in front of the obstacle");
    test_check(physics_remove(&rig->world, rig->body) == PHYSICS_OK, "clear camera path");
    float step_s = 0.5f / (float)frames;
    for (size_t i = 0; i < frames; i++) {
        status = camera_step_chase(&rig->camera, &rig->scene, obstacles, step_s);
        test_check(status == CAMERA_OK, "extend at frame rate");
    }
    float halfway = start + CAMERA_TEST_DISTANCE_M * 0.5f;
    test_check(test_near(mat_translation(rig->scene.nodes[rig->eye].local).z, halfway),
               "timed midpoint");
    status = camera_step_chase(&rig->camera, &rig->scene, obstacles, 1);
    test_check(status == CAMERA_OK, "finish extension");
    float eye_z = mat_translation(rig->scene.nodes[rig->eye].local).z;
    test_check(test_near(eye_z, CAMERA_TEST_DISTANCE_M),
               "reaches the exact clear endpoint without overshoot");
}

static void test_camera_near_wall(void)
{
    camera_test_rig_t rig = {0};
    if (!test_check(test_camera_build_rig(&rig), "near wall setup"))
        return;
    if (!test_check(scene_set_position(&rig.scene, rig.prop, vec_make(0, 1, 1.35f)) == SCENE_OK,
                    "move wall near the target"))
        return;
    scene_update(&rig.scene);
    camera_obstacles_t obstacles = { .world = &rig.world };
    camera_status_t status = camera_step_chase(&rig.camera, &rig.scene, obstacles, 0);
    test_check(status == CAMERA_OK, "new wall retracts instantly");
    vec3_t eye = mat_translation(rig.scene.nodes[rig.eye].local);
    test_check(eye.z > 0 && eye.z <= 0.35f && vec_length(eye) < CAMERA_TEST_CFG.chase.min_length_m,
               "near obstacle takes precedence over the overlap fallback");
}

static void test_camera_interpolated_wall(float wall_motion_m)
{
    /* Keep both graphs off the WebAssembly stack. Setup resets the rig for each case. */
    static camera_test_rig_t rig;
    static scene_t presentation;
    if (!test_check(test_camera_build_rig(&rig), "interpolated wall setup"))
        return;
    vec3_t wall = vec_make(0, 1, rig.camera.cfg.chase.distance_m * CAMERA_TEST_MIDPOINT);
    vec3_t target = vec_make(0, 0, -CAMERA_TEST_TARGET_MPS * CAMERA_TEST_STEP_S);
    if (!test_check(scene_set_position(&rig.scene, rig.prop, wall) == SCENE_OK &&
                    scene_snapshot(&rig.scene) == SCENE_OK &&
                    scene_set_position(&rig.scene, rig.camera.follow.slot, target) == SCENE_OK,
                    "move target one tick away from wall"))
        return;
    wall.z += wall_motion_m;
    if (!test_check(scene_set_position(&rig.scene, rig.prop, wall) == SCENE_OK, "wall motion"))
        return;
    scene_update(&rig.scene);
    camera_obstacles_t obstacles = { .world = &rig.world };
    if (!test_check(camera_step_chase(&rig.camera, &rig.scene, obstacles, 0) == CAMERA_OK,
                    "fit boom to simulation"))
        return;
    scene_update(&rig.scene);
    float extension = rig.camera.extension;
    vec3_t simulated = mat_translation(rig.scene.nodes[rig.eye].world);
    if (!test_check(scene_interpolate(&rig.scene, &presentation, CAMERA_TEST_EARLY_ALPHA)
                    == SCENE_OK, "interpolate near start of tick"))
        return;
    float front = mat_translation(presentation.nodes[rig.prop].world).z - rig.box.half_m.z;
    test_check(mat_translation(presentation.nodes[rig.eye].world).z > front,
               "unadjusted eye intersects the wall");
    test_check(camera_clamp_chase(&rig.camera, &presentation, obstacles) == CAMERA_OK,
               "fit boom to displayed poses");
    vec3_t eye = mat_translation(presentation.nodes[rig.eye].world);
    test_check(test_near(eye.z, front - rig.camera.cfg.chase.clearance_m),
               "displayed eye keeps its clearance from the displayed wall");
    test_check(rig.camera.extension == extension &&
               test_near_vec(mat_translation(rig.scene.nodes[rig.eye].world), simulated),
               "display adjustment leaves simulation and extension unchanged");
}

static void test_camera_diagonal(void)
{
    camera_test_rig_t rig = {0};
    if (!test_check(test_camera_build_rig(&rig), "mesh diagonal setup"))
        return;
    float heights[] = {0, 0, 0, 0, 0, 0, 0, 0, 4};
    terrain_t terrain = { .height_m = heights, .grid = 3, .cell_m = 1 };
    camera_obstacles_t obstacles = { .terrain = &terrain };
    size_t target = rig.camera.follow.slot;
    vec3_t start = CAMERA_TEST_DIAGONAL_TARGET;
    if (!test_check(scene_set_position(&rig.scene, target, start) == SCENE_OK,
                    "aim across raised diagonal"))
        return;
    scene_update(&rig.scene);
    test_check(camera_step_chase(&rig.camera, &rig.scene, obstacles, 0) == CAMERA_OK,
               "probe raised diagonal");
    scene_update(&rig.scene);
    vec3_t eye = mat_translation(rig.scene.nodes[rig.eye].world);
    test_check(eye.z > 0 && eye.z < 0.5f && eye.y > 4 * eye.z + rig.camera.cfg.chase.clearance_m,
               "eye remains above the near triangle");
    /* At this midpoint, the mesh is at 2 m and the bilinear surface is at 1 m. */
    start.z = start.x;
    test_check(scene_set_position(&rig.scene, target, start) == SCENE_OK,
               "place target under the diagonal");
    scene_update(&rig.scene);
    test_check(camera_step_chase(&rig.camera, &rig.scene, obstacles, 0) == CAMERA_OK &&
               rig.camera.extension == 0, "diagonal above target leaves no clear segment");
}

static void test_camera_partial_boom(void)
{
    /* The two scene graphs together exceed the WebAssembly test stack. */
    static camera_test_rig_t rig;
    static scene_t view;
    if (!test_check(test_camera_build_rig(&rig), "partial boom setup"))
        return;
    /* Full-boom samples are 1.25 m apart. A wall places the eye on the 0.5 m diagonal,
     * where the ground is at 2 m and the uncorrected eye would be at 1.7 m. */
    rig.camera.cfg.chase.terrain_samples = 4;
    float heights[] = {0, 0, 0, 0, 0, 0, 0, 0, 4};
    terrain_t terrain = { .height_m = heights, .grid = 3, .cell_m = 1 };
    size_t target = rig.camera.follow.slot;
    camera_obstacles_t obstacles = { .world = &rig.world };
    vec3_t start = CAMERA_TEST_DIAGONAL_TARGET;
    float wall_z_m = start.x + rig.box.half_m.z + rig.camera.cfg.chase.clearance_m;
    vec3_t wall = vec_make(0, 1, wall_z_m);
    if (!test_check(scene_set_position(&rig.scene, target, start) == SCENE_OK &&
                    scene_set_position(&rig.scene, rig.prop, wall) == SCENE_OK,
                    "set partial boom endpoints"))
        return;
    scene_update(&rig.scene);
    if (!test_check(camera_step_chase(&rig.camera, &rig.scene, obstacles, 0) == CAMERA_OK &&
                    test_near(rig.camera.extension, 0.1f), "wall alone shortens the boom"))
        return;
    obstacles = (camera_obstacles_t){ .terrain = &terrain };
    test_check(scene_interpolate(&rig.scene, &view, 1) == SCENE_OK &&
               camera_clamp_chase(&rig.camera, &view, obstacles) == CAMERA_OK &&
               test_near(mat_translation(view.nodes[rig.eye].world).z, 0) &&
               test_near(rig.camera.extension, 0.1f), "displayed eye checks its actual endpoint");
    test_check(camera_step_chase(&rig.camera, &rig.scene, obstacles, 0) == CAMERA_OK &&
               rig.camera.extension == 0, "recovering eye checks its actual endpoint");
    obstacles.world = &rig.world;
    test_check(camera_step_chase(&rig.camera, &rig.scene, obstacles, 1) == CAMERA_OK &&
               rig.camera.extension == 0, "wall-limited eye also respects terrain");
}

static void test_camera_stale_binding(void)
{
    scene_t scene = {0};
    camera_t camera = {0};
    size_t eye = NN_NONE;
    size_t target = NN_NONE;
    if (!test_check(scene_add(&scene, &target, NN_NONE) == SCENE_OK &&
                    scene_add(&scene, &eye, target) == SCENE_OK &&
                    camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK &&
                    camera_attach(&camera, &scene, eye, target) == CAMERA_OK, "bind camera"))
        return;
    if (!test_check(scene_set_parent(&scene, eye, NN_NONE) == SCENE_OK &&
                    scene_remove(&scene, target) == SCENE_OK &&
                    scene_add(&scene, &target, NN_NONE) == SCENE_OK, "replace target"))
        return;
    test_check(camera_update(&camera, &scene) == CAMERA_ERR_SCENE, "reject replacement target");
    if (!test_check(camera_attach(&camera, &scene, eye, target) == CAMERA_OK &&
                    scene_remove(&scene, eye) == SCENE_OK &&
                    scene_add(&scene, &eye, NN_NONE) == SCENE_OK, "replace eye"))
        return;
    mat4_t view = mat_identity();
    test_check(camera_view(&camera, &scene, &view) == CAMERA_ERR_SCENE, "reject replacement eye");
    test_check(camera_detach(&camera, &scene) == CAMERA_ERR_SCENE, "never move a replacement eye");
}

static void test_camera_near_ground(void)
{
    enum { GRID = 9, CENTER = GRID / 2 };
    camera_test_rig_t rig = {0};
    if (!test_check(test_camera_build_rig(&rig), "close terrain setup"))
        return;
    float heights[GRID * GRID] = {0};
    heights[CENTER * GRID + CENTER] = -1;
    heights[(CENTER + 1) * GRID + CENTER] = 4;
    terrain_t terrain = { .height_m = heights, .grid = GRID, .cell_m = 1 };
    camera_obstacles_t obstacles = { .terrain = &terrain };
    camera_status_t status = camera_step_chase(&rig.camera, &rig.scene, obstacles, 0);
    test_check(status == CAMERA_OK, "close slope");
    vec3_t eye = mat_translation(rig.scene.nodes[rig.eye].local);
    float ground = 0;
    test_check(terrain_height(&terrain, &ground, eye.x, eye.z) == TERRAIN_OK, "ground at eye");
    test_check(eye.z > 0 && vec_length(eye) < CAMERA_TEST_CFG.chase.min_length_m &&
               eye.y >= ground + CAMERA_TEST_CFG.chase.clearance_m, "eye stays above near ground");
    heights[CENTER * GRID + CENTER] = 1;
    status = camera_step_chase(&rig.camera, &rig.scene, obstacles, 0);
    test_check(status == CAMERA_OK && test_near_vec(mat_translation(rig.scene.nodes[rig.eye].local),
                                                    vec_zero()), "buried target holds zero boom");
}

static void test_camera_replay_hash(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "replay chase setup"))
        return;
    camera_obstacles_t obstacles = { .world = &rig->world };
    nn_ref_t simulation[] = {rig->camera.follow, rig->world.bodies[rig->body].node};
    if (!test_check(camera_step_chase(&rig->camera, &rig->scene, obstacles, 0) == CAMERA_OK &&
                    scene_set_position(&rig->scene, rig->prop, vec_make(9, 1, 2)) == SCENE_OK,
                    "retract camera and move obstruction aside"))
        return;
    scene_update(&rig->scene);
    uint64_t full = 0;
    uint64_t selected = 0;
    uint64_t hash = 0;
    test_check(replay_hash(&rig->world, &full) == REPLAY_OK &&
               replay_hash_nodes(&rig->world, &selected, simulation, 2) == REPLAY_OK,
               "hash before camera extension");
    float before = rig->camera.extension;
    test_check(camera_step_chase(&rig->camera, &rig->scene, obstacles, 0.125f) == CAMERA_OK &&
               rig->camera.extension > before, "frame time advances the camera without a tick");
    test_check(replay_hash(&rig->world, &hash) == REPLAY_OK && hash != full,
               "full-scene hash includes the frame-driven camera");
    test_check(replay_hash_nodes(&rig->world, &hash, simulation, 2) == REPLAY_OK &&
               hash == selected, "simulation hash survives camera extension");
}

static void test_camera_timed_cases(void)
{
    camera_test_rig_t *rig = calloc(1, sizeof(*rig));
    if (!test_check(rig != NULL, "allocate the motion fixture"))
        return;
    test_camera_motion_errors();
    test_camera_shake(rig);
    test_camera_shake_wall(rig);
    test_camera_shake_corner(rig);
    test_camera_shake_contact(rig);
    test_camera_shake_turn(rig);
    test_camera_rates(rig);
    test_camera_fixed_target(rig);
    test_camera_transition(rig);
    test_camera_reset(rig);
    test_camera_display_motion(rig);
    test_camera_replay_hash(rig);
    test_camera_extension(rig, 30);
    test_camera_extension(rig, 120);
    free(rig);
}

static void test_camera_motion_errors(void)
{
    camera_t camera = {0};
    camera_cfg_t bad = CAMERA_TEST_CFG;
    if (!test_check(camera_init(&camera, bad) == CAMERA_OK, "motion validation setup"))
        return;
    bad.motion.motion_scale = 1.1f;
    test_check(camera_init(&camera, bad) == CAMERA_ERR_ARG, "motion scale must be in range");
    bad.motion = CAMERA_TEST_MOTION;
    bad.motion.lead_hz = NAN;
    test_check(camera_init(&camera, bad) == CAMERA_ERR_ARG, "invalid lead frequency rejected");
    bad.motion = CAMERA_TEST_MOTION;
    bad.motion.speed_fov_rad = 3;
    test_check(camera_init(&camera, bad) == CAMERA_ERR_ARG, "widened lens stays below pi");
    test_check(camera_add_trauma(&camera, -1) == CAMERA_ERR_ARG &&
               camera_add_trauma(&camera, INFINITY) == CAMERA_ERR_ARG &&
               camera_add_trauma(NULL, 1) == CAMERA_ERR_ARG, "invalid trauma rejected");
}

static void test_camera_shake(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "shake setup"))
        return;
    camera_t *camera = &rig->camera;
    camera_obstacles_t clear = {0};
    mat4_t base = rig->scene.nodes[rig->eye].local;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    nn_ref_t nodes[] = {camera->follow, rig->world.bodies[rig->body].node};
    uint64_t before = 0;
    test_check(replay_hash_nodes(&rig->world, &before, nodes, 2) == REPLAY_OK &&
               camera_step_chase(camera, &rig->scene, clear, 0) == CAMERA_OK &&
               memcmp(&base, &rig->scene.nodes[rig->eye].local, sizeof(base)) == 0,
               "no trauma and no lead preserve the original matrix bit for bit");
    test_check(camera_add_trauma(camera, 0.75f) == CAMERA_OK &&
               camera_add_trauma(camera, 0.75f) == CAMERA_OK && camera->motion.trauma == 1,
               "trauma saturates at one");
    bool rotated = false;
    bool shifted = false;
    for (size_t i = 1; i <= 120; i++) {
        if (!test_check(scene_snapshot(&rig->scene) == SCENE_OK &&
                        camera_step_chase(camera, &rig->scene, clear, 1.0f / 120) == CAMERA_OK,
                        "shake frame"))
            return;
        scene_update(&rig->scene);
        test_camera_shake_sample(&rotated, &shifted, camera->motion, i);
        if (i == 2)
            test_camera_refresh(rig, nodes, before);
    }
    test_check(rotated && shifted && camera->motion.trauma == 0 &&
               memcmp(&base, &rig->scene.nodes[rig->eye].local, sizeof(base)) == 0,
               "decay returns exactly to the unshaken pose");
}

static void test_camera_shake_sample(bool *rotated, bool *shifted, camera_motion_t motion,
                                     size_t index)
{
    assert(rotated && shifted);
    float trauma = (float)motion.trauma;
    float strength = trauma * trauma;
    float bound = CAMERA_TEST_MOTION.shake_rad * strength;
    vec3_t angles = motion.angles_rad;
    test_check(fabsf(trauma - (1 - (float)index / 120)) < 1e-6f &&
               fabsf(angles.x) <= bound + 1e-6f &&
               fabsf(angles.y) <= bound + 1e-6f && fabsf(angles.z) <= bound + 1e-6f &&
               fabsf(motion.shift_m) <= CAMERA_TEST_MOTION.shake_m * strength + 1e-6f,
               "all shake channels respect the quadratic bound");
    *rotated |= angles.x != 0 && angles.y != 0 && angles.z != 0;
    *shifted |= motion.shift_m != 0;
}

static void test_camera_refresh(camera_test_rig_t *rig, const nn_ref_t *nodes, uint64_t before)
{
    assert(rig && nodes);
    scene_node_t *eye = &rig->scene.nodes[rig->eye];
    test_check(test_near_vec(eye->previous.position, eye->position) &&
               test_near_vec(eye->previous.rotation.imaginary, eye->rotation.imaginary) &&
               test_near(eye->previous.rotation.w, eye->rotation.w),
               "frame-driven shake updates both pose endpoints");
    mat4_t held = eye->local;
    double trauma = rig->camera.motion.trauma;
    test_check(camera_update(&rig->camera, &rig->scene) == CAMERA_OK, "untimed frame");
    scene_update(&rig->scene);
    test_check(memcmp(&held, &eye->local, sizeof(held)) == 0 &&
               rig->camera.motion.trauma == trauma,
               "untimed refresh neither accumulates shake nor consumes trauma");
    uint64_t after = 0;
    test_check(replay_hash_nodes(&rig->world, &after, nodes, 2) == REPLAY_OK &&
               before == after, "shake does not change the simulation hash");
}

static void test_camera_shake_wall(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "shake wall setup"))
        return;
    rig->camera.cfg.motion = CAMERA_TEST_MOTION;
    rig->camera.cfg.motion.shake_m = 1;
    rig->camera.cfg.motion.decay_s = 60;
    float face = 1.15f - rig->box.half_m.x - rig->camera.cfg.chase.clearance_m;
    bool blocked = false;
    for (size_t i = 0; i < 90; i++) {
        vec3_t eye = test_camera_wall_eye(rig, vec_make(1.15f, 2, 5));
        test_check(eye.x <= face + 1e-6f && test_near(eye.z, 5),
                   "side wall clips translation without shortening a clear boom");
        blocked |= fabsf(eye.x - face) < 1e-6f;
    }
    test_check(blocked, "noise reached the inflated side wall");
    for (size_t i = 0; i < 90; i++) {
        vec3_t eye = test_camera_wall_eye(rig, vec_make(0, 1, 2));
        test_check(eye.z <= 1 - rig->camera.cfg.chase.clearance_m + 1e-6f &&
                   fabsf(eye.x) <= rig->camera.extension,
                   "front wall limits the eye and scales lateral movement");
    }
}

static vec3_t test_camera_wall_eye(camera_test_rig_t *rig, vec3_t box)
{
    assert(rig);
    camera_obstacles_t obstacles = { .world = &rig->world };
    test_check(scene_set_position(&rig->scene, rig->prop, box) == SCENE_OK, "place shake wall");
    scene_update(&rig->scene);
    test_check(camera_add_trauma(&rig->camera, 1) == CAMERA_OK &&
               camera_step_chase(&rig->camera, &rig->scene, obstacles, CAMERA_TEST_STEP_S) ==
                   CAMERA_OK, "shaken wall frame");
    scene_update(&rig->scene);
    return mat_translation(rig->scene.nodes[rig->eye].world);
}

static void test_camera_shake_corner(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "shake corner setup"))
        return;
    camera_obstacles_t obstacles = {.world = &rig->world};
    camera_t *camera = &rig->camera;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera->cfg.motion.seed = 0;
    camera->cfg.motion.shake_m = 0.3f;
    vec3_t corner = vec_make(-1.15f, 1, 2);
    if (!test_check(scene_set_position(&rig->scene, rig->prop, corner) == SCENE_OK, "corner"))
        return;
    scene_update(&rig->scene);
    if (!test_check(camera_add_trauma(camera, 1) == CAMERA_OK &&
                    camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK,
                    "prime a shaken camera beside a corner"))
        return;
    scene_update(&rig->scene);
    vec3_t eye = mat_translation(rig->scene.nodes[rig->eye].world);
    float pad = camera->cfg.chase.clearance_m;
    float face = corner.x + rig->box.half_m.x + pad;
    float far_z = corner.z + rig->box.half_m.z + pad;
    test_check(eye.z == CAMERA_TEST_DISTANCE_M && eye.x < 0 &&
               eye.x * far_z >= face * eye.z && camera->motion.shift_m == eye.x,
               "shake keeps the target visible past the inflated corner");
    rig->world.bodies[rig->body].trigger = true;
    test_check(camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK &&
               camera->motion.shift_m == -camera->cfg.motion.shake_m,
               "a trigger corner cannot clip the lateral camera motion");
    test_check(physics_remove(&rig->world, rig->body) == PHYSICS_OK &&
               camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK &&
               camera->motion.shift_m == -camera->cfg.motion.shake_m,
               "removing the corner restores the full lateral offset");
}

static void test_camera_shake_contact(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "oblique wall setup"))
        return;
    camera_t *camera = &rig->camera;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera->cfg.motion.seed = 0;
    if (!test_check(scene_set_euler_immediate(&rig->scene, camera->follow.slot,
                                             vec_make(0, -0.3f, 0)) == SCENE_OK &&
                    camera_add_trauma(camera, 1) == CAMERA_OK, "prime shake against a wall"))
        return;
    const float step_m = 0.0002f;
    const size_t frames = 16;
    for (size_t i = 0; i < frames; ++i)
        test_camera_wall_contact(rig, 1.5f - (float)i * step_m);
}

static void test_camera_wall_contact(camera_test_rig_t *rig, float wall_z)
{
    assert(rig);
    camera_obstacles_t obstacles = { .world = &rig->world };
    camera_t *camera = &rig->camera;
    vec3_t wall = vec_make(0, 1, wall_z);
    if (!test_check(scene_set_position_immediate(&rig->scene, rig->prop, wall) == SCENE_OK,
                    "move oblique wall"))
        return;
    scene_update(&rig->scene);
    if (!test_check(camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK,
                    "move the wall toward the target"))
        return;
    scene_update(&rig->scene);
    vec3_t eye = mat_translation(rig->scene.nodes[rig->eye].world);
    float face = wall_z - rig->box.half_m.z - camera->cfg.chase.clearance_m;
    float expected = -camera->extension * camera->cfg.motion.shake_m;
    test_check(eye.z <= face + 1e-6f && camera->motion.shift_m == expected,
               "shake away from a near wall stays continuous");
}

static void test_camera_shake_turn(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "shake turn setup"))
        return;
    camera_t *camera = &rig->camera;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera->cfg.motion.seed = 0;
    camera->cfg.chase.extension_s = 0;
    vec3_t wall = vec_make(0, 1, 3.12f);
    if (!test_check(scene_set_position(&rig->scene, rig->prop, wall) == SCENE_OK &&
                    camera_add_trauma(camera, 1) == CAMERA_OK, "prime a wall turn"))
        return;
    const float yaw_step = 0.001f;
    const float max_step_m = 0.005f;
    const int32_t steps = 40;
    float previous = 0;
    float peak = 0;
    for (int32_t i = -steps; i <= steps; ++i) {
        float shift = test_camera_turn_step(rig, (float)i * yaw_step);
        if (!test_check(i == -steps || fabsf(shift - previous) <= max_step_m,
                        "shake tapers through a tangent turn"))
            return;
        peak = fmaxf(peak, fabsf(shift));
        previous = shift;
    }
    test_check(peak > 0.05f && fabsf(previous) < max_step_m, "turn reaches both limits");
}

static float test_camera_turn_step(camera_test_rig_t *rig, float yaw_rad)
{
    assert(rig);
    camera_obstacles_t obstacles = { .world = &rig->world };
    vec3_t turn = vec_make(0, yaw_rad, 0);
    size_t follow = rig->camera.follow.slot;
    test_check(scene_set_euler_immediate(&rig->scene, follow, turn) == SCENE_OK, "turn target");
    scene_update(&rig->scene);
    test_check(camera_step_chase(&rig->camera, &rig->scene, obstacles, 0) == CAMERA_OK,
               "turn across a wall at constant trauma");
    return rig->camera.motion.shift_m;
}

static void test_camera_motion(camera_test_rig_t *rig, mat4_t *pose,
                               mat4_t *lens, size_t frames)
{
    assert(rig && pose && lens && frames);
    if (!test_check(test_camera_build_rig(rig), "spring camera setup"))
        return;
    camera_t *camera = &rig->camera;
    camera_obstacles_t clear = {0};
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera->cfg.motion.decay_s = 2;
    if (!test_check(camera_step_chase(camera, &rig->scene, clear, 0) == CAMERA_OK &&
                    camera_add_trauma(camera, 1) == CAMERA_OK, "prime spring camera"))
        return;
    test_camera_climb(rig, frames);
    *pose = rig->scene.nodes[rig->eye].world;
    test_check(vec_near(camera->motion.lead.value, vec_make(2, 0, 0), 1e-4f),
               "lead converges to planar velocity times lead time");
    test_check(fabsf(camera->motion.fov_rad - 0.15f) < 1e-5f &&
               camera_projection(camera, lens, 1) == CAMERA_OK, "two half-lives at half speed");
    camera->cfg.motion.motion_scale = 0;
    mat4_t unscaled = mat_identity();
    test_check(camera_projection(camera, &unscaled, 1) == CAMERA_OK, "unscaled projection");
    test_check(camera_step_chase(camera, &rig->scene, clear, 0) == CAMERA_OK, "comfort refresh");
    scene_update(&rig->scene);
    test_check(vec_near(camera->motion.angles_rad, vec_zero(), 0) && camera->motion.shift_m == 0 &&
               unscaled.m[0] > lens->m[0] && test_near(unscaled.m[0], 1 / tanf(0.5f)),
               "zero comfort scale removes shake and FOV change");
    vec3_t look = mat_forward(rig->scene.nodes[rig->eye].world);
    test_check(vec_near(look, vec_normalize(vec_make(2, -2, -5)), 1e-4f),
               "look target leads while shake is disabled");
    test_camera_reverse(rig, frames);
}

static void test_camera_climb(camera_test_rig_t *rig, size_t frames)
{
    assert(rig && frames);
    camera_obstacles_t clear = {0};
    size_t target = rig->camera.follow.slot;
    float dt = 1.0f / (float)frames;
    for (size_t i = 1; i <= frames; i++) {
        float time = (float)i / (float)frames;
        vec3_t point = vec_make(4 * time, 3 + time, 0);
        test_check(scene_set_position(&rig->scene, target, point) == SCENE_OK, "climbing target");
        scene_update(&rig->scene);
        test_check(camera_step_chase(&rig->camera, &rig->scene, clear, dt) == CAMERA_OK,
                   "moving target");
        scene_update(&rig->scene);
        float y = mat_translation(rig->scene.nodes[rig->eye].world).y;
        test_check(i != 1 || (y > 2 && y < 3 && rig->scene.nodes[rig->eye].parent == target),
                   "height spring damps a jump while retaining the parent link");
    }
}

static void test_camera_reverse(camera_test_rig_t *rig, size_t frames)
{
    assert(rig && frames);
    camera_t *camera = &rig->camera;
    camera_obstacles_t clear = {0};
    size_t target = camera->follow.slot;
    float dt = 1.0f / (float)frames;
    for (size_t i = 1; i <= frames; i++) {
        vec3_t position = vec_make(4 - 16 * (float)i / (float)frames, 4, 0);
        test_check(scene_set_position(&rig->scene, target, position) == SCENE_OK, "reverse");
        scene_update(&rig->scene);
        test_check(camera_step_chase(camera, &rig->scene, clear, dt) == CAMERA_OK,
                   "track reversal");
        test_check(vec_length(camera->motion.lead.value) <= 3.00001f, "lead stays clamped");
        if (i == 1)
            test_check(camera->motion.lead.value.x > 0, "reversal does not snap the lead");
    }
    test_check(test_near(camera->motion.lead.value.x, -3), "fast reverse reaches the lead limit");
}

static void test_camera_fixed_target(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "fixed target setup"))
        return;
    camera_t *camera = &rig->camera;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera_obstacles_t obstacles = {.world = &rig->world};
    physics_desc_t desc = {.node = camera->follow.slot, .radius_m = 0.5f, .inverse_mass = 1};
    size_t body = 0;
    rig->world.gravity_mps2 = vec_zero();
    if (!test_check(physics_remove(&rig->world, rig->body) == PHYSICS_OK &&
                    physics_add(&rig->world, &body, desc) == PHYSICS_OK &&
                    physics_set_velocity(&rig->world, body, vec_make(8, 0, 0)) == PHYSICS_OK &&
                    camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK,
                    "prime a dynamic follow body"))
        return;
    for (size_t i = 0; i < 120; ++i) {
        if (i % 2)
            test_check(physics_step(&rig->world, NULL, 1.0f / 60) == PHYSICS_OK, "fixed tick");
        scene_update(&rig->scene);
        test_check(camera_step_chase(camera, &rig->scene, obstacles, 1.0f / 120) == CAMERA_OK,
                   "render twice per fixed update");
    }
    test_check(test_near(camera->motion.lead.value.x, 3) &&
               test_near(camera->motion.fov_rad, 0.3f), "unchanged speed on zero-step frames");
    camera->cfg.motion.lead_s = 0;
    camera->cfg.motion.speed_fov_rad = 0;
    test_check(camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK &&
               vec_near(camera->motion.lead.value, vec_zero(), 0) && camera->motion.fov_rad == 0,
               "disabled effects clear on an untimed refresh");
}

static void test_camera_transition(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "transition setup"))
        return;
    camera_t *camera = &rig->camera;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera->cfg.motion.shake_hz = 0;
    camera_obstacles_t clear = {0};
    test_check(camera_add_trauma(camera, 1) == CAMERA_OK &&
               camera_step_chase(camera, &rig->scene, clear, 0.5f) == CAMERA_OK &&
               camera->motion.trauma == 0.5 && camera->motion.shift_m == 0,
               "decay continues while noise is muted");
    camera->cfg.motion.shake_hz = CAMERA_TEST_MOTION.shake_hz;
    test_check(camera_step_chase(camera, &rig->scene, clear, 0) == CAMERA_OK, "shake on");
    scene_update(&rig->scene);
    mat4_t before = rig->scene.nodes[rig->eye].world;
    test_check(camera_detach(camera, &rig->scene) == CAMERA_OK, "detach while shaken");
    scene_update(&rig->scene);
    mat4_t after = rig->scene.nodes[rig->eye].world;
    for (size_t i = 0; i < MAT_FLOATS; ++i)
        test_check(test_near(before.m[i], after.m[i]), "free camera retains the full pose");
}

static void test_camera_rates(camera_test_rig_t *rig)
{
    assert(rig);
    mat4_t pose = {0};
    mat4_t lens = {0};
    test_camera_motion(rig, &pose, &lens, 60);
    const size_t rates[] = {120, 240};
    for (size_t index = 0; index < sizeof(rates) / sizeof(rates[0]); ++index) {
        mat4_t other_pose = {0};
        mat4_t other_lens = {0};
        test_camera_motion(rig, &other_pose, &other_lens, rates[index]);
        for (size_t i = 0; i < MAT_FLOATS; ++i) {
            test_check(fabsf(pose.m[i] - other_pose.m[i]) < 1e-4f &&
                       fabsf(lens.m[i] - other_lens.m[i]) < 1e-4f,
                       "60, 120 and 240 Hz agree on pose and projection");
        }
    }
}

static void test_camera_reset(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "camera reset setup"))
        return;
    camera_t *camera = &rig->camera;
    camera_obstacles_t clear = {0};
    vec3_t spawn = vec_make(10, 6, -4);
    if (!test_check(camera_step_chase(camera, &rig->scene, clear, 0) == CAMERA_OK &&
                    scene_set_position_immediate(&rig->scene, camera->follow.slot, spawn) ==
                        SCENE_OK, "move the target with motion disabled"))
        return;
    scene_update(&rig->scene);
    if (!test_check(camera_step_chase(camera, &rig->scene, clear, 0) == CAMERA_OK,
                    "refresh at the new position while paused"))
        return;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    test_check(camera_step_chase(camera, &rig->scene, clear, 1.0f / 60) == CAMERA_OK &&
               camera->motion.height.value == spawn.y &&
               vec_near(camera->motion.lead.value, vec_zero(), 0) && camera->motion.fov_rad == 0,
               "enabling motion on a stationary target cannot replay a paused move");
}

static void test_camera_display_motion(camera_test_rig_t *rig)
{
    if (!test_check(test_camera_build_rig(rig), "moving display wall setup"))
        return;
    camera_t *camera = &rig->camera;
    camera->cfg.motion = CAMERA_TEST_MOTION;
    camera->cfg.motion.seed = 0;
    camera_obstacles_t obstacles = { .world = &rig->world };
    vec3_t side = vec_make(-1.15f, 2, 5);
    vec3_t clear = vec_make(-3, 2, 5);
    vec3_t rise = vec_make(0, 0.25f, 0);
    if (!test_check(scene_set_position(&rig->scene, rig->prop, side) == SCENE_OK,
                    "place a side wall"))
        return;
    scene_update(&rig->scene);
    if (!test_check(camera_step_chase(camera, &rig->scene, obstacles, 0) == CAMERA_OK &&
                    scene_snapshot(&rig->scene) == SCENE_OK &&
                    scene_set_position(&rig->scene, rig->prop, clear) == SCENE_OK &&
                    scene_set_position(&rig->scene, camera->follow.slot, rise) == SCENE_OK,
                    "lift the target and slide the wall away"))
        return;
    scene_update(&rig->scene);
    if (!test_check(camera_add_trauma(camera, 1) == CAMERA_OK &&
                    camera_step_chase(camera, &rig->scene, obstacles, CAMERA_TEST_STEP_S)
                    == CAMERA_OK, "shake at full extension"))
        return;
    scene_update(&rig->scene);
    /* The displayed wall needs an independent graph alongside the simulation rig. */
    scene_t *view = malloc(sizeof(*view));
    if (!test_check(view != NULL, "allocate the second graph"))
        return;
    test_camera_display(rig, view);
    free(view);
}

static void test_camera_display(camera_test_rig_t *rig, scene_t *view)
{
    assert(rig && view);
    if (!test_check(scene_interpolate(&rig->scene, view, 0) == SCENE_OK, "previous wall pose"))
        return;
    camera_obstacles_t obstacles = { .world = &rig->world };
    const camera_t *camera = &rig->camera;
    float face = mat_translation(view->nodes[rig->prop].world).x + rig->box.half_m.x +
                 camera->cfg.chase.clearance_m;
    mat4_t original = rig->scene.nodes[rig->eye].world;
    vec3_t simulated = mat_translation(original);
    float shift = camera->motion.shift_m;
    test_check(simulated.x < face && camera->extension == 1,
               "the shifted eye alone would clip the previous wall");
    if (!test_check(camera_clamp_chase(camera, view, obstacles) == CAMERA_OK,
                    "fit the shaken eye to the displayed wall"))
        return;
    mat4_t displayed = view->nodes[rig->eye].world;
    vec3_t eye = mat_translation(displayed);
    test_check(eye.x >= face - 1e-6f && eye.x < 0 && test_near(eye.z, simulated.z),
               "clip only the unsafe part of the lateral shake");
    test_check(test_near(eye.y, simulated.y) &&
               test_near_vec(mat_forward(displayed), mat_forward(original)),
               "preserve the filtered world height and angular shake");
    test_check(camera->motion.shift_m == shift && camera->extension == 1 &&
               test_near_vec(mat_translation(rig->scene.nodes[rig->eye].world), simulated),
               "display clipping leaves the simulation and shake history unchanged");
}

static void test_camera_trigger(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    camera_t camera = {0};
    size_t root = NN_NONE;
    size_t eye = NN_NONE;
    size_t prop = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(test_add_root(&scene, &root, vec_zero()) &&
                    scene_add(&scene, &eye, root) == SCENE_OK &&
                    test_add_root(&scene, &prop, vec_make(0, 1, 2)) &&
                    camera_init(&camera, CAMERA_TEST_CFG) == CAMERA_OK &&
                    camera_attach(&camera, &scene, eye, root) == CAMERA_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK, "trigger camera"))
        return;
    physics_desc_t trigger = {
        .node = prop, .shape = PHYSICS_SHAPE_AABB, .half_m = {1, 1, 1}, .trigger = true
    };
    scene_update(&scene);
    if (!test_check(physics_add(&world, &body, trigger) == PHYSICS_OK &&
                    camera_update_obstructed(&camera, &scene, NULL, &world) == CAMERA_OK,
                    "camera trigger setup"))
        return;
    scene_update(&scene);
    test_check(test_near(mat_translation(scene.nodes[eye].world).z, CAMERA_TEST_DISTANCE_M),
               "trigger volumes never obstruct the boom");
}
