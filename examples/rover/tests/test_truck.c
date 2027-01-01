/* Drive the generated truck into a world bound and replay the impact without a window. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "nn3d/camera.h"
#include "nn3d/control_replay.h"
#include "nn3d/gltf.h"
#include "nn3d/replay.h"
#include "nn3d/wheel.h"

enum { GAS, BRAKE, PARK, STEER };
enum { HZ = 60, WARMUP = 15, TICKS = HZ - WARMUP, GRID = 17 };
static const float STEP_S = 1.0f / (float)HZ;
static const float EPSILON_M = 0.0001f;
static const float PITCH_LIMIT_RAD = 0.45f;
static const float ROLL_LIMIT_RAD = 0.35f;
static const float TRAVEL_M = 0.28f;
static const float RADIUS_M = 0.44f;
static const vec3_t HALF_M = {1.1f, 0.8f, 2.65f};
static const physics_bounds_t BOUNDS = {.min_x = -8, .max_x = 8, .min_z = -3.65f, .max_z = 8};
static const control_vehicle_cfg_t DRIVE = {
    .actions = {.throttle = GAS, .brake = BRAKE, .parking_brake = PARK, .steer = STEER},
    .wheelbase_m = 3.6f, .accel_mps2 = 6, .brake_mps2 = 12, .parking_brake_mps2 = 18,
    .drag_mps2 = 1.5f, .max_speed_mps = 13, .reverse_mps = 5, .steer_positive_right = true,
    .steer_limit_rad = 0.55f, .steer_rate_rad_s = 1.8f
};
static const char *const PIVOTS[] = {"FL", "FR", "RL", "RR"};
enum { WHEELS = sizeof(PIVOTS) / sizeof(PIVOTS[0]) };

typedef struct {
    scene_t scene;
    terrain_t ground;
    physics_world_t world;
    input_t input;
    control_t control;
    wheel_rig_t rig;
    wheel_motion_t motion;
    nn_ref_t parts[WHEELS + 1];
} truck_t;

/* Place the public asset and read neutral hub coordinates from its named transforms. */
static bool truck_place(truck_t *truck, const gltf_asset_t *asset, size_t root);

/* Fit the chassis to a flat practice strip with one metre of forward travel. */
static bool truck_init(truck_t *truck, const gltf_asset_t *asset);

/* Run the same held throttle through a full tick or an isolated prediction tick. */
static bool truck_step(truck_t *truck, physics_world_t *scratch, uint64_t *hash);

/* Check that all four world-space tyres rolled the measured distance along -Z. */
static bool truck_rolled(const truck_t *truck, const scene_t *scene, float metres);

/* Hold throttle long enough to stay pinned, then rewind and match every simulated pose. */
static bool truck_replay(truck_t *truck);

/* Orbit the stopped truck. The camera must hold its angle and leave steering alone. */
static bool truck_orbit(truck_t *truck);

/* Each scenery model must load independently and expose its documented root. */
static bool truck_prop(scene_t *scene, const char *path, const char *name);

int main(int argc, char **argv)
{
    static truck_t truck;
    gltf_asset_t *asset = NULL;
    if (argc != 5 || !truck_prop(&truck.scene, argv[2], "Fir") ||
        !truck_prop(&truck.scene, argv[3], "Boulder") ||
        !truck_prop(&truck.scene, argv[4], "TrailPost")) {
        fprintf(stderr, "Rover scenery failed to load\n");
        return EXIT_FAILURE;
    }
    if (gltf_asset_create(&asset, argv[1]) != GLTF_OK) {
        fprintf(stderr, "Could not load the truck GLB\n");
        return EXIT_FAILURE;
    }
    bool ready = truck_init(&truck, asset);
    gltf_asset_destroy(asset);
    bool passed = ready && truck_replay(&truck);
    terrain_deinit(&truck.ground);
    if (!passed) {
        fprintf(stderr, "%s\n", ready ? "Truck motion or rollback failed" :
                                         "Truck placement or binding failed");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

static bool truck_prop(scene_t *scene, const char *path, const char *name)
{
    gltf_asset_t *asset = NULL;
    if (scene_init(scene) != SCENE_OK || gltf_asset_create(&asset, path) != GLTF_OK)
        return false;
    gltf_instance_t instance = {0};
    gltf_placement_t place = {.parent = NN_NONE, .instance = &instance};
    size_t needed = 0;
    nn_ref_t node = NN_REF_NONE;
    bool ok = gltf_asset_info(asset).meshes > 0 &&
              gltf_scene_add(scene, &needed, asset, place) == GLTF_OK &&
              gltf_instance_find(&instance, &node, name) == GLTF_OK;
    gltf_asset_destroy(asset);
    return ok;
}

static bool truck_place(truck_t *truck, const gltf_asset_t *asset, size_t root)
{
    scene_t *scene = &truck->scene;
    wheel_rig_t *rig = &truck->rig;
    gltf_instance_t instance = {0};
    gltf_placement_t placement = {.parent = root, .instance = &instance};
    size_t needed = 0;
    *rig = (wheel_rig_t){
        .count = WHEELS, .wheelbase_m = DRIVE.wheelbase_m,
        .pitch_limit_rad = PITCH_LIMIT_RAD,
        .roll_limit_rad = ROLL_LIMIT_RAD
    };
    if (gltf_scene_add(scene, &needed, asset, placement) != GLTF_OK ||
        scene_capture_ref(scene, &rig->anchor, root) != SCENE_OK ||
        gltf_instance_find(&instance, &rig->body, "Body") != GLTF_OK)
        return false;
    truck->parts[WHEELS] = rig->body;
    for (size_t i = 0; i < rig->count; ++i) {
        wheel_cfg_t *wheel = &rig->wheels[i];
        size_t slot = NN_NONE;
        if (gltf_instance_find(&instance, &wheel->node, PIVOTS[i]) != GLTF_OK ||
            scene_resolve_ref(scene, &slot, wheel->node) != SCENE_OK ||
            scene_position(scene, &wheel->hub_m, slot) != SCENE_OK ||
            fabsf(wheel->hub_m.y - (RADIUS_M - HALF_M.y)) > EPSILON_M)
            return false;
        wheel->radius_m = RADIUS_M;
        wheel->travel_m = TRAVEL_M;
        wheel->steers = PIVOTS[i][0] == 'F';
        if (wheel->steers != (wheel->hub_m.z < 0) || (PIVOTS[i][1] == 'L') != (wheel->hub_m.x < 0))
            return false;
        truck->parts[i] = wheel->node;
    }
    return true;
}

static bool truck_init(truck_t *truck, const gltf_asset_t *asset)
{
    scene_t *scene = &truck->scene;
    physics_world_t *world = &truck->world;
    size_t root = NN_NONE;
    size_t body = NN_NONE;
    if (scene_init(scene) != SCENE_OK || scene_add(scene, &root, NN_NONE) != SCENE_OK ||
        scene_set_position(scene, root, vec_make(0, HALF_M.y, 0)) != SCENE_OK ||
        !truck_place(truck, asset, root) ||
        terrain_init_flat(&truck->ground, GRID, 1, 0) != TERRAIN_OK ||
        input_init(&truck->input, (input_map_t){0}) != INPUT_OK)
        return false;
    input_script_enable(&truck->input, true);
    input_script_axis(&truck->input, GAS, 1);
    physics_desc_t box = {
        .node = root, .shape = PHYSICS_SHAPE_AABB, .half_m = HALF_M, .inverse_mass = 1
    };
    control_cfg_t cfg = {.scene = scene, .physics = world, .input = &truck->input};
    if (physics_init(world, scene) != PHYSICS_OK || physics_add(world, &body, box) != PHYSICS_OK ||
        physics_set_bounds(world, body, &BOUNDS) != PHYSICS_OK ||
        control_init(&truck->control, cfg) != CONTROL_OK ||
        control_attach(&truck->control, root, body, CONTROL_DRIVE_PHYSICS) != CONTROL_OK ||
        control_vehicle_bind(&truck->control, DRIVE) != CONTROL_OK ||
        wheel_rig_reset(scene, &truck->ground, &truck->rig, truck->motion) != WHEEL_OK)
        return false;
    scene_update(scene);
    return truck_rolled(truck, scene, 0);
}

static bool truck_step(truck_t *truck, physics_world_t *scratch, uint64_t *hash)
{
    scene_t *scene = &truck->scene;
    control_t *control = &truck->control;
    physics_world_t *world = &truck->world;
    size_t root = NN_NONE;
    vec3_t before, after, angles;
    if (scene_resolve_ref(scene, &root, truck->rig.anchor) != SCENE_OK ||
        scene_position(scene, &before, root) != SCENE_OK || scene_snapshot(scene) != SCENE_OK ||
        control_latch(control) != CONTROL_OK || control_drive(control, STEP_S) != CONTROL_OK)
        return false;
    physics_step_context_t context = {.scratch = scratch, .terrain = &truck->ground};
    physics_status_t status = scratch ? physics_step_single(world, control->body, context, STEP_S)
                                      : physics_step(world, &truck->ground, STEP_S);
    if (status != PHYSICS_OK || scene_position(scene, &after, root) != SCENE_OK ||
        scene_euler(scene, &angles, root) != SCENE_OK)
        return false;
    truck->motion.distance_m += control_vehicle_moved(before, after, angles.y);
    truck->motion.steer_rad = control->vehicle.steer_rad;
    if (wheel_rig_step(scene, &truck->ground, &truck->rig, truck->motion) != WHEEL_OK)
        return false;
    scene_update(scene);
    return replay_hash_nodes(world, hash, truck->parts, WHEELS + 1) == REPLAY_OK;
}

static bool truck_rolled(const truck_t *truck, const scene_t *scene, float metres)
{
    size_t slot = NN_NONE;
    vec3_t position;
    if (scene_resolve_ref(scene, &slot, truck->rig.anchor) != SCENE_OK ||
        scene_world_position(scene, &position, slot) != SCENE_OK ||
        !vec_near(position, vec_make(0, HALF_M.y, -metres), EPSILON_M) ||
        fabsf(truck->motion.distance_m - metres) > EPSILON_M)
        return false;
    float spin = -metres / RADIUS_M;
    vec3_t forward = vec_make(0, sinf(spin), -cosf(spin));
    for (size_t i = 0; i < WHEELS; ++i) {
        mat4_t pose;
        if (scene_resolve_ref(scene, &slot, truck->parts[i]) != SCENE_OK ||
            scene_world(scene, &pose, slot) != SCENE_OK ||
            !vec_near(mat_forward(pose), forward, EPSILON_M) ||
            fabsf(mat_translation(pose).y - RADIUS_M) > EPSILON_M)
            return false;
    }
    return true;
}

static bool truck_replay(truck_t *truck)
{
    static physics_world_t scratch;
    static scene_t view;
    uint64_t hash = 0;
    uint64_t trace[TICKS];
    for (size_t i = 0; i < WARMUP; ++i) {
        if (!truck_step(truck, NULL, &hash))
            return false;
    }
    control_state_t saved = {0};
    wheel_motion_t motion = truck->motion;
    if (!(motion.distance_m > 0 && motion.distance_m < 1) ||
        control_save(&truck->control, &saved) != CONTROL_OK)
        return false;
    for (size_t i = 0; i < TICKS; ++i) {
        if (!truck_step(truck, NULL, &trace[i]))
            return false;
    }
    if (!truck_rolled(truck, &truck->scene, 1) || !truck_orbit(truck) ||
        !truck_step(truck, NULL, &hash) || hash != trace[TICKS - 1])
        return false;
    truck->motion = motion;
    if (control_restore(&truck->control, &saved) != CONTROL_OK ||
        wheel_rig_reset(&truck->scene, &truck->ground, &truck->rig, motion) != WHEEL_OK ||
        scene_interpolate(&truck->scene, &view, 0) != SCENE_OK ||
        !truck_rolled(truck, &view, motion.distance_m))
        return false;
    for (size_t i = 0; i < TICKS; ++i) {
        if (!truck_step(truck, &scratch, &hash) || hash != trace[i]) {
            fprintf(stderr, "Truck replay diverged at tick %zu\n", i + WARMUP + 1);
            return false;
        }
    }
    return truck_rolled(truck, &truck->scene, 1);
}

static bool truck_orbit(truck_t *truck)
{
    camera_cfg_t cfg = {
        .lens = {.fov_y_rad = 1, .near_m = 0.1f, .far_m = 250},
        .chase = {.distance_m = 6, .height_m = 2, .min_length_m = 0.5f, .terrain_samples = 16,
                  .yaw_per_px = 1, .recentre_rad_s = 1}
    };
    camera_t camera;
    camera_obstacles_t obstacles = {.world = &truck->world, .terrain = &truck->ground};
    scene_t *scene = &truck->scene;
    size_t root = NN_NONE;
    size_t eye = NN_NONE;
    if (scene_resolve_ref(scene, &root, truck->rig.anchor) != SCENE_OK ||
        scene_add(scene, &eye, NN_NONE) != SCENE_OK || camera_init(&camera, cfg) != CAMERA_OK ||
        camera_attach(&camera, scene, eye, root) != CAMERA_OK ||
        camera_add_yaw(&camera, 1) != CAMERA_OK)
        return false;
    scene_update(scene);
    if (camera_step_chase(&camera, scene, obstacles, STEP_S) != CAMERA_OK)
        return false;
    scene_update(scene);
    vec3_t position;
    return camera.yaw_rad == -1 && scene_world_position(scene, &position, eye) == SCENE_OK &&
           position.x < 0 && truck_rolled(truck, scene, 1);
}
