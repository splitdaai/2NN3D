/* camera.c: owns chase-boom and free-camera poses. Forward is local -Z. */

#include <assert.h>
#include <math.h>

#include "nn3d/camera.h"
#include "nn3d/id.h"

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define CAMERA_TRY(expr)                        \
    do {                                        \
        camera_status_t camera_try_s_ = (expr); \
        if (camera_try_s_ != CAMERA_OK)         \
            return camera_try_s_;               \
    } while (0)

/* Samples the safe fraction along the attached camera's world-space boom. */
static camera_status_t camera_find_limit(const camera_t *camera, float *out, const scene_t *scene,
                                         camera_obstacles_t obstacles);

/* Rejects a removed camera or follow node before accessing its slot. */
static camera_status_t camera_validate_binding(const camera_t *camera, const scene_t *scene);

/* Maps a scene status into CAMERA_ERR_SCENE. */
static camera_status_t camera_from_scene(scene_status_t status);

/* Maps a mat status into a camera status. */
static camera_status_t camera_from_mat(mat_status_t status);

/* Writes the chase local matrix from the boom. */
static camera_status_t camera_write_chase(camera_t *camera, scene_t *scene, float fraction);

/* Returns the last unobstructed terrain fraction in out_fraction. */
static camera_status_t camera_probe_ground(float *out_fraction, physics_ray_t ray,
                                          const terrain_t *terrain, size_t samples);

/* True when the lens and the boom limits describe a usable camera. */
static bool camera_cfg_is_valid(camera_cfg_t cfg);

vec3_t camera_boom(float boom_rad, float distance_m, float height_m)
{
    float lift = sinf(boom_rad) * distance_m + height_m;
    float back = cosf(boom_rad) * distance_m;

    return vec_make(0.0f, lift, back);
}

vec3_t camera_euler_from_forward(vec3_t forward)
{
    vec3_t unit = vec_normalize(forward);
    float pitch = asinf(vec_clampf(unit.y, -1.0f, 1.0f));
    float yaw = atan2f(-unit.x, -unit.z);

    return vec_make(pitch, yaw, 0.0f);
}

camera_status_t camera_init(camera_t *camera, camera_cfg_t cfg)
{
    if (camera == NULL || !camera_cfg_is_valid(cfg))
        return CAMERA_ERR_ARG;

    *camera = (camera_t){
        .cfg = cfg,
        .node = NN_REF_NONE,
        .follow = NN_REF_NONE,
        .boom_rad = cfg.chase.boom_min_rad
    };
    return CAMERA_OK;
}

camera_status_t camera_attach(camera_t *camera, scene_t *scene, size_t camera_node, size_t follow)
{
    if (camera == NULL || scene == NULL)
        return CAMERA_ERR_ARG;
    if (nn_is_none(camera_node) || nn_is_none(follow))
        return CAMERA_ERR_ARG;

    nn_ref_t node_ref = {0};
    nn_ref_t follow_ref = {0};
    CAMERA_TRY(camera_from_scene(scene_capture_ref(scene, &node_ref, camera_node)));
    CAMERA_TRY(camera_from_scene(scene_capture_ref(scene, &follow_ref, follow)));
    CAMERA_TRY(camera_from_scene(scene_set_parent(scene, camera_node, follow)));
    CAMERA_TRY(camera_from_scene(scene_set_pose(scene, camera_node, SCENE_POSE_MANUAL)));
    camera->node = node_ref;
    camera->follow = follow_ref;
    return camera_write_chase(camera, scene, 1);
}

camera_status_t camera_detach(camera_t *camera, scene_t *scene)
{
    mat4_t world = mat_identity();

    if (camera == NULL || scene == NULL)
        return CAMERA_ERR_ARG;
    CAMERA_TRY(camera_validate_binding(camera, scene));

    CAMERA_TRY(camera_from_scene(scene_world(scene, &world, camera->node.slot)));
    vec3_t position = mat_translation(world);
    vec3_t euler = camera_euler_from_forward(mat_forward(world));
    CAMERA_TRY(camera_from_scene(scene_set_parent(scene, camera->node.slot, NN_NONE)));
    CAMERA_TRY(camera_from_scene(scene_set_pose(scene, camera->node.slot, SCENE_POSE_TRS)));
    CAMERA_TRY(camera_from_scene(scene_set_position(scene, camera->node.slot, position)));
    CAMERA_TRY(camera_from_scene(scene_set_euler(scene, camera->node.slot, euler)));
    camera->follow = NN_REF_NONE;
    return CAMERA_OK;
}

camera_status_t camera_add_boom(camera_t *camera, float delta_px)
{
    if (camera == NULL)
        return CAMERA_ERR_ARG;

    camera_chase_t chase = camera->cfg.chase;
    camera->boom_rad = vec_clampf(camera->boom_rad + delta_px * chase.boom_per_px,
                                  chase.boom_min_rad, chase.boom_max_rad);
    return CAMERA_OK;
}

camera_status_t camera_update(camera_t *camera, scene_t *scene)
{
    if (camera == NULL || scene == NULL)
        return CAMERA_ERR_ARG;
    CAMERA_TRY(camera_validate_binding(camera, scene));
    if (nn_ref_is_none(camera->follow))
        return CAMERA_OK;
    return camera_write_chase(camera, scene, 1);
}

camera_status_t camera_update_obstructed(camera_t *camera, scene_t *scene,
                                         const terrain_t *terrain, const physics_world_t *world)
{
    if (camera == NULL)
        return CAMERA_ERR_ARG;
    camera_obstacles_t obstacles = { .world = world, .terrain = terrain };
    /* One full travel time reaches any safe fraction, including on the first frame after reset. */
    return camera_step_chase(camera, scene, obstacles, camera->cfg.chase.extension_s);
}

camera_status_t camera_step_chase(camera_t *camera, scene_t *scene, camera_obstacles_t obstacles,
                                  float elapsed_s)
{
    if (camera == NULL || scene == NULL)
        return CAMERA_ERR_ARG;
    CAMERA_TRY(camera_validate_binding(camera, scene));
    if (!isfinite(elapsed_s) || elapsed_s < 0)
        return CAMERA_ERR_ARG;
    if (obstacles.world != NULL && obstacles.world->scene != scene)
        return CAMERA_ERR_ARG;
    if (nn_ref_is_none(camera->follow))
        return CAMERA_OK;
    float safe = 1;
    CAMERA_TRY(camera_find_limit(camera, &safe, scene, obstacles));
    float duration = camera->cfg.chase.extension_s;
    float extended = duration > 0 ? camera->extension + elapsed_s / duration : 1;
    return camera_write_chase(camera, scene, fminf(safe, extended));
}

camera_status_t camera_view(const camera_t *camera, const scene_t *scene, mat4_t *out_view)
{
    mat4_t world = mat_identity();

    if (camera == NULL || scene == NULL || out_view == NULL)
        return CAMERA_ERR_ARG;
    CAMERA_TRY(camera_validate_binding(camera, scene));
    CAMERA_TRY(camera_from_scene(scene_world(scene, &world, camera->node.slot)));
    return camera_from_mat(mat_rigid_inverse(out_view, world));
}

camera_status_t camera_projection(const camera_t *camera, mat4_t *out_projection, float aspect)
{
    if (camera == NULL || out_projection == NULL)
        return CAMERA_ERR_ARG;

    mat_perspective_t frustum = {
        .fov_y_rad = camera->cfg.lens.fov_y_rad,
        .aspect = aspect,
        .near_m = camera->cfg.lens.near_m,
        .far_m = camera->cfg.lens.far_m
    };
    return camera_from_mat(mat_perspective(out_projection, frustum));
}

static camera_status_t camera_find_limit(const camera_t *camera, float *out, const scene_t *scene,
                                         camera_obstacles_t obstacles)
{
    assert(camera != NULL && out != NULL && scene != NULL);
    mat4_t parent = mat_identity();
    CAMERA_TRY(camera_from_scene(scene_world(scene, &parent, camera->follow.slot)));
    camera_chase_t chase = camera->cfg.chase;
    vec3_t boom = camera_boom(camera->boom_rad, chase.distance_m, chase.height_m);
    vec3_t target = vec_make(0, chase.look_height_m, 0);
    physics_ray_t ray = { .clearance_m = chase.clearance_m, .ignore_node = camera->follow.slot,
                          .ignore_triggers = true,
                          .start = mat_mul_point(parent, target),
                         .delta = mat_mul_dir(parent, vec_sub(boom, target)) };
    float ground = 1;
    if (obstacles.terrain != NULL)
        CAMERA_TRY(camera_probe_ground(&ground, ray, obstacles.terrain, chase.terrain_samples));
    float bodies = 1;
    if (obstacles.world != NULL) {
        physics_status_t status = physics_cast_segment(&bodies, obstacles.world, ray);
        if (status != PHYSICS_OK)
            return CAMERA_ERR_SCENE;
    }
    float length = vec_length(ray.delta);
    if (!(length > 0))
        return CAMERA_ERR_DEGENERATE;
    float minimum = fminf(1, chase.min_length_m / length);
    /* When already inside a body there is no clear segment. Otherwise even a wall
     * closer than min_length_m must stop the eye on its near side. */
    float body_limit = bodies == 0 ? minimum : bodies;
    *out = fminf(ground, body_limit);
    return CAMERA_OK;
}

static camera_status_t camera_validate_binding(const camera_t *camera, const scene_t *scene)
{
    assert(camera != NULL && scene != NULL);
    if (nn_ref_is_none(camera->node))
        return CAMERA_ERR_ARG;
    size_t slot = NN_NONE;
    CAMERA_TRY(camera_from_scene(scene_resolve_ref(scene, &slot, camera->node)));
    if (!nn_ref_is_none(camera->follow))
        return camera_from_scene(scene_resolve_ref(scene, &slot, camera->follow));
    return CAMERA_OK;
}

static camera_status_t camera_from_scene(scene_status_t status)
{
    if (status != SCENE_OK)
        return CAMERA_ERR_SCENE;
    return CAMERA_OK;
}

static camera_status_t camera_from_mat(mat_status_t status)
{
    if (status == MAT_ERR_ARG)
        return CAMERA_ERR_ARG;
    if (status != MAT_OK)
        return CAMERA_ERR_DEGENERATE;
    return CAMERA_OK;
}

static camera_status_t camera_write_chase(camera_t *camera, scene_t *scene, float fraction)
{
    camera_chase_t chase = camera->cfg.chase;
    vec3_t boom = camera_boom(camera->boom_rad, chase.distance_m, chase.height_m);
    vec3_t target = vec_make(0.0f, chase.look_height_m, 0.0f);
    mat4_t local = mat_identity();

    assert(!nn_ref_is_none(camera->node));
    CAMERA_TRY(camera_from_mat(mat_camera_world(&local, boom, target, vec_up())));
    vec3_t eye = vec_add(target, vec_scale(vec_sub(boom, target), fraction));
    local = mat_mul(mat_translate(vec_sub(eye, boom)), local);
    CAMERA_TRY(camera_from_scene(scene_set_local(scene, camera->node.slot, local)));
    camera->extension = fraction;
    return CAMERA_OK;
}

static bool camera_cfg_is_valid(camera_cfg_t cfg)
{
    if (cfg.lens.fov_y_rad <= 0.0f || cfg.lens.near_m <= 0.0f)
        return false;
    if (cfg.lens.far_m <= cfg.lens.near_m)
        return false;
    if (!isfinite(cfg.chase.clearance_m) || cfg.chase.clearance_m < 0 ||
        !isfinite(cfg.chase.min_length_m) || cfg.chase.min_length_m <= 0)
        return false;
    if (!isfinite(cfg.chase.extension_s) || cfg.chase.extension_s < 0)
        return false;
    return cfg.chase.terrain_samples > 0 && cfg.chase.boom_min_rad <= cfg.chase.boom_max_rad;
}

static camera_status_t camera_probe_ground(float *out_fraction, physics_ray_t ray,
                                          const terrain_t *terrain, size_t samples)
{
    assert(out_fraction != NULL && terrain != NULL && samples > 0);
    float start_height = 0;
    terrain_status_t start = terrain_height(terrain, &start_height, ray.start.x, ray.start.z);
    if (start != TERRAIN_OK)
        return CAMERA_ERR_ARG;
    if (ray.start.y <= start_height + ray.clearance_m) {
        *out_fraction = 0;
        return CAMERA_OK;
    }
    *out_fraction = 1;
    for (size_t idx = 0; idx < samples; idx++) {
        float fraction = (float)(idx + 1) / (float)samples;
        vec3_t point = vec_add(ray.start, vec_scale(ray.delta, fraction));
        float height = 0;
        terrain_status_t status = terrain_height(terrain, &height, point.x, point.z);
        if (status != TERRAIN_OK)
            return CAMERA_ERR_ARG;
        if (point.y <= height + ray.clearance_m) {
            *out_fraction = (float)idx / (float)samples;
            break;
        }
    }
    return CAMERA_OK;
}
