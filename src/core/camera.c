/* camera.c: owns chase-boom and free-camera poses. Forward is local -Z. */

#include <assert.h>
#include <math.h>

#include "nn3d/camera.h"
#include "nn3d/id.h"

static const float CAMERA_PI = 3.14159265358979323846f;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define CAMERA_TRY(expr)                        \
    do {                                        \
        camera_status_t camera_try_s_ = (expr); \
        if (camera_try_s_ != CAMERA_OK)         \
            return camera_try_s_;               \
    } while (0)

/* Samples the safe fraction along the attached camera's world-space boom. */
static camera_status_t camera_find_limit(const camera_t *camera, float *out, mat4_t parent,
                                         camera_obstacles_t obstacles, vec3_t lift);

/* Advances only the presentation history. A failed pose update discards these changes. */
static void camera_advance(camera_t *camera, vec3_t position, const physics_world_t *world,
                           float elapsed_s);

/* Find the dynamic body bound to this allocation, if supplied by the caller. */
static const physics_body_t *camera_follow_body(const physics_world_t *world, nn_ref_t follow);

/* Follows a linearly moving height over one frame with a critically damped spring. */
static ease_spring_t camera_follow(ease_spring_t spring, float from, float to, float hz, float dt);

/* Samples four seeded, smoothly interpolated channels without consuming simulation RNG. */
static void camera_shake(camera_t *camera, float elapsed_s);

/* Smooth value noise in [-1,1] between consecutive lattice samples. */
static float camera_noise(double phase, uint32_t seed);

/* One repeatable signed lattice value in [-1,1]. */
static float camera_lattice(uint32_t cell, uint32_t seed);

/* Converts a world displacement to the rigid follow frame. */
static vec3_t camera_local_dir(mat4_t parent, vec3_t direction);

/* Writes the damped pose and bounded shake without interpolating the offsets a second time. */
static camera_status_t camera_present(camera_t *camera, scene_t *scene, mat4_t parent,
                                      camera_obstacles_t obstacles, float fraction);

/* Returns the safe fraction of a segment. A zero body fraction uses the caller's fallback. */
static camera_status_t camera_probe(float *out, physics_ray_t ray, camera_obstacles_t obstacles,
                                    size_t samples, float fallback);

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
    camera->motion = (camera_motion_t){0};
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
    if (!vec_near(camera->motion.angles_rad, vec_zero(), 0)) {
        /* Forward alone loses the displayed roll when leaving a shaken chase view. */
        mat4_t level = quat_matrix(quat_from_euler(euler));
        vec3_t right = mat_right(world);
        euler.z = atan2f(vec_dot(right, mat_up_axis(level)), vec_dot(right, mat_right(level)));
    }
    CAMERA_TRY(camera_from_scene(scene_set_parent(scene, camera->node.slot, NN_NONE)));
    CAMERA_TRY(camera_from_scene(scene_set_pose(scene, camera->node.slot, SCENE_POSE_TRS)));
    CAMERA_TRY(camera_from_scene(scene_set_position_immediate(scene, camera->node.slot, position)));
    CAMERA_TRY(camera_from_scene(scene_set_euler_immediate(scene, camera->node.slot, euler)));
    camera->follow = NN_REF_NONE;
    camera->motion = (camera_motion_t){0};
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

camera_status_t camera_add_trauma(camera_t *camera, float amount)
{
    if (camera == NULL || !isfinite(amount) || amount < 0)
        return CAMERA_ERR_ARG;
    camera->motion.trauma = fmin(1, camera->motion.trauma + amount);
    return CAMERA_OK;
}

camera_status_t camera_update(camera_t *camera, scene_t *scene)
{
    return camera_update_obstructed(camera, scene, NULL, NULL);
}

camera_status_t camera_update_obstructed(camera_t *camera, scene_t *scene,
                                         const terrain_t *terrain, const physics_world_t *world)
{
    if (camera == NULL)
        return CAMERA_ERR_ARG;
    camera_obstacles_t obstacles = { .world = world, .terrain = terrain };
    /* An untimed refresh reaches the safe fraction without spending any trauma or spring time. */
    camera_t next = *camera;
    if (!nn_ref_is_none(next.follow))
        next.extension = 1;
    CAMERA_TRY(camera_step_chase(&next, scene, obstacles, 0));
    *camera = next;
    return CAMERA_OK;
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
    mat4_t parent;
    CAMERA_TRY(camera_from_scene(scene_world(scene, &parent, camera->follow.slot)));
    camera_t next = *camera;
    vec3_t position = mat_translation(parent);
    camera_advance(&next, position, obstacles.world, elapsed_s);
    float lag = next.motion.height.value - position.y;
    vec3_t lift = camera_local_dir(parent, vec_make(0, lag, 0));
    float safe = 1;
    CAMERA_TRY(camera_find_limit(&next, &safe, parent, obstacles, lift));
    float duration = camera->cfg.chase.extension_s;
    float extended = duration > 0 ? camera->extension + elapsed_s / duration : 1;
    CAMERA_TRY(camera_present(&next, scene, parent, obstacles, fminf(safe, extended)));
    *camera = next;
    return CAMERA_OK;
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
        .fov_y_rad = camera->cfg.lens.fov_y_rad +
                     camera->motion.fov_rad * camera->cfg.motion.motion_scale,
        .aspect = aspect,
        .near_m = camera->cfg.lens.near_m,
        .far_m = camera->cfg.lens.far_m
    };
    return camera_from_mat(mat_perspective(out_projection, frustum));
}

static camera_status_t camera_find_limit(const camera_t *camera, float *out, mat4_t parent,
                                         camera_obstacles_t obstacles, vec3_t lift)
{
    assert(camera != NULL && out != NULL);
    camera_chase_t chase = camera->cfg.chase;
    vec3_t boom = camera_boom(camera->boom_rad, chase.distance_m, chase.height_m);
    vec3_t target = vec_make(0, chase.look_height_m, 0);
    physics_ray_t ray = { .clearance_m = chase.clearance_m, .ignore_node = camera->follow.slot,
                          .start = mat_mul_point(parent, target),
                          .delta = mat_mul_dir(parent, vec_sub(vec_add(boom, lift), target)) };
    float length = vec_length(ray.delta);
    if (!(length > 0))
        return CAMERA_ERR_DEGENERATE;
    float minimum = fminf(1, chase.min_length_m / length);
    return camera_probe(out, ray, obstacles, chase.terrain_samples, minimum);
}

static camera_status_t camera_probe(float *out, physics_ray_t ray, camera_obstacles_t obstacles,
                                    size_t samples, float fallback)
{
    float ground = 1;
    if (obstacles.terrain != NULL)
        CAMERA_TRY(camera_probe_ground(&ground, ray, obstacles.terrain, samples));
    float bodies = 1;
    if (obstacles.world != NULL) {
        physics_status_t status = physics_cast_segment(&bodies, obstacles.world, ray);
        if (status != PHYSICS_OK)
            return CAMERA_ERR_SCENE;
    }
    /* When already inside a body there is no clear segment. Otherwise even a wall
     * closer than min_length_m must stop the eye on its near side. */
    float body_limit = bodies == 0 ? fallback : bodies;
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

static vec3_t camera_local_dir(mat4_t parent, vec3_t direction)
{
    return vec_make(vec_dot(mat_right(parent), direction), vec_dot(mat_up_axis(parent), direction),
                    -vec_dot(mat_forward(parent), direction));
}

static const physics_body_t *camera_follow_body(const physics_world_t *world, nn_ref_t follow)
{
    if (world == NULL || world->count > PHYSICS_MAX_BODIES)
        return NULL;
    for (size_t i = 0; i < world->count; ++i) {
        const physics_body_t *body = &world->bodies[i];
        if (body->occupied && body->inverse_mass > 0 &&
            body->node.slot == follow.slot && body->node.generation == follow.generation &&
            isfinite(body->velocity_mps.x) && isfinite(body->velocity_mps.z))
            return body;
    }
    return NULL;
}

static void camera_advance(camera_t *camera, vec3_t position, const physics_world_t *world,
                           float elapsed_s)
{
    camera_motion_cfg_t cfg = camera->cfg.motion;
    camera_motion_t *motion = &camera->motion;
    camera_shake(camera, elapsed_s);
    if (!motion->sampled || cfg.follow_hz == 0)
        motion->height = (ease_spring_t){ .value = position.y };
    if (!motion->sampled) {
        motion->previous_m = position;
        motion->sampled = true;
    }
    bool lead = cfg.lead_s > 0 && cfg.lead_max_m > 0 && cfg.lead_hz > 0;
    bool fov = cfg.full_speed_mps > 0 && cfg.fov_half_life_s > 0 && cfg.speed_fov_rad > 0;
    if (!lead)
        motion->lead = (ease_spring_vec_t){0};
    if (!fov)
        motion->fov_rad = 0;
    if (elapsed_s == 0) {
        /* A disabled channel restarts here. Keep samples for active filters
         * until the next timed frame, including a shared planar sample. */
        if (cfg.follow_hz == 0)
            motion->previous_m.y = position.y;
        if (!lead && !fov) {
            motion->previous_m.x = position.x;
            motion->previous_m.z = position.z;
        }
        return;
    }

    if (cfg.follow_hz > 0) {
        motion->height = camera_follow(motion->height, motion->previous_m.y, position.y,
                                      cfg.follow_hz, elapsed_s);
    }
    vec3_t delta = vec_sub(position, motion->previous_m);
    motion->previous_m = position;
    if (!lead && !fov)
        return;

    /* Fixed-step poses can repeat for several display frames. Differencing them would
     * alternate between zero and a burst that saturates the lead and lens limits. */
    const physics_body_t *body = camera_follow_body(world, camera->follow);
    double vx = body ? body->velocity_mps.x : (double)delta.x / elapsed_s;
    double vz = body ? body->velocity_mps.z : (double)delta.z / elapsed_s;
    double speed = hypot(vx, vz);
    if (lead) {
        double length = fmin(speed * cfg.lead_s, cfg.lead_max_m);
        double scale = speed > 0 ? length / speed : 0;
        vec3_t goal = vec_make((float)(vx * scale), 0, (float)(vz * scale));
        motion->lead = ease_spring_vec(motion->lead, goal, cfg.lead_hz, 1, elapsed_s);
    }
    if (fov) {
        float goal = cfg.speed_fov_rad * (float)fmin(1, speed / cfg.full_speed_mps);
        motion->fov_rad = ease_damp(motion->fov_rad, goal, cfg.fov_half_life_s, elapsed_s);
    }
}

static ease_spring_t camera_follow(ease_spring_t spring, float from, float to, float hz, float dt)
{
    const double turn = 6.28318530717958647693;
    const double twice = 2;
    spring = ease_spring(spring, from, hz, 1, dt);
    if (from == to)
        return spring;
    /* Add the exact response to a ramp from zero to (to - from). Using the final height
     * for the entire frame would advance a climbing target by half a frame on average. */
    double h = turn * hz * dt;
    double tail = exp(-h);
    double rise = -expm1(-h);
    double delta = (double)to - from;
    spring.value += (float)(delta * (1 + tail - twice * rise / h));
    spring.velocity += (float)(delta * (rise - h * tail) / dt);
    return spring;
}

static float camera_lattice(uint32_t cell, uint32_t seed)
{
    /* The MurmurHash3 finalizer mixes adjacent lattice points before interpolation. */
    enum { FIRST = 16, SECOND = 13 };
    const uint32_t first = UINT32_C(0x85ebca6b);
    const uint32_t second = UINT32_C(0xc2b2ae35);
    const double half_range = 2147483647.5;
    uint32_t value = cell ^ seed;
    value = (value ^ (value >> FIRST)) * first;
    value = (value ^ (value >> SECOND)) * second;
    value ^= value >> FIRST;
    return (float)(value / half_range - 1);
}

static float camera_noise(double phase, uint32_t seed)
{
    uint32_t cell = (uint32_t)phase;
    float blend = ease_eval(EASE_SMOOTHSTEP, (float)(phase - cell));
    float left = camera_lattice(cell, seed);
    float right = camera_lattice(cell + 1, seed);
    return vec_clampf(left + (right - left) * blend, -1, 1);
}

static void camera_shake(camera_t *camera, float elapsed_s)
{
    const double period = 4294967296.0;
    const uint32_t pitch = UINT32_C(0x83ca4921);
    const uint32_t yaw = UINT32_C(0xe308d987);
    const uint32_t roll = UINT32_C(0x17f6928f);
    camera_motion_cfg_t cfg = camera->cfg.motion;
    camera_motion_t *motion = &camera->motion;
    motion->angles_rad = vec_zero();
    motion->shift_m = 0;
    if (cfg.decay_s <= 0)
        return;
    motion->trauma = fmax(0, motion->trauma - (double)elapsed_s / cfg.decay_s);
    if (cfg.shake_hz <= 0)
        return;
    motion->phase = fmod(motion->phase + (double)elapsed_s * cfg.shake_hz, period);
    float strength = (float)(motion->trauma * motion->trauma) * cfg.motion_scale;
    if (strength == 0)
        return;
    vec3_t noise = vec_make(camera_noise(motion->phase, cfg.seed ^ pitch),
                            camera_noise(motion->phase, cfg.seed ^ yaw),
                            camera_noise(motion->phase, cfg.seed ^ roll));
    motion->angles_rad = vec_scale(noise, cfg.shake_rad * strength);
    motion->shift_m = camera_noise(motion->phase, cfg.seed) * (cfg.shake_m * strength);
}

static camera_status_t camera_present(camera_t *camera, scene_t *scene, mat4_t parent,
                                      camera_obstacles_t obstacles, float fraction)
{
    camera_motion_t *motion = &camera->motion;
    float lag = motion->height.value - mat_translation(parent).y;
    if (lag == 0 && motion->shift_m == 0 && vec_near(motion->angles_rad, vec_zero(), 0) &&
        vec_near(motion->lead.value, vec_zero(), 0))
        return camera_write_chase(camera, scene, fraction);

    camera_chase_t chase = camera->cfg.chase;
    vec3_t boom = camera_boom(camera->boom_rad, chase.distance_m, chase.height_m);
    vec3_t target = vec_make(0, chase.look_height_m, 0);
    vec3_t lift = camera_local_dir(parent, vec_make(0, lag, 0));
    vec3_t arm = vec_sub(vec_add(boom, lift), target);
    vec3_t eye = vec_add(target, vec_scale(arm, fraction));
    motion->shift_m *= fraction;
    if (motion->shift_m != 0) {
        /* A wall beside the eye can miss the boom entirely. Sweep the lateral shift too. */
        vec3_t shift = vec_make(motion->shift_m, 0, 0);
        physics_ray_t ray = { .start = mat_mul_point(parent, eye),
                              .delta = mat_mul_dir(parent, shift),
                              .clearance_m = chase.clearance_m,
                              .ignore_node = camera->follow.slot };
        float safe = 1;
        CAMERA_TRY(camera_probe(&safe, ray, obstacles, chase.terrain_samples, 0));
        motion->shift_m *= safe;
        eye.x += motion->shift_m;
    }
    vec3_t lead = camera_local_dir(parent, motion->lead.value);
    vec3_t forward = vec_sub(vec_add(target, lead), boom);
    if (vec_length(forward) == 0)
        forward = vec_sub(target, boom);
    quat_t aim = quat_from_euler(camera_euler_from_forward(forward));
    quat_t rotation = quat_mul(aim, quat_from_euler(motion->angles_rad));
    size_t node = camera->node.slot;
    CAMERA_TRY(camera_from_scene(scene_set_pose(scene, node, SCENE_POSE_TRS)));
    CAMERA_TRY(camera_from_scene(scene_set_scale(scene, node, vec_make(1, 1, 1))));
    CAMERA_TRY(camera_from_scene(scene_set_position_immediate(scene, node, eye)));
    CAMERA_TRY(camera_from_scene(scene_set_rotation_immediate(scene, node, rotation)));
    camera->extension = fraction;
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
    camera_motion_cfg_t motion = cfg.motion;
    float values[] = { motion.motion_scale, motion.decay_s, motion.shake_hz, motion.shake_rad,
                       motion.shake_m, motion.lead_s, motion.lead_max_m, motion.lead_hz,
                       motion.follow_hz, motion.speed_fov_rad, motion.full_speed_mps,
                       motion.fov_half_life_s };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++)
        if (!isfinite(values[i]) || values[i] < 0)
            return false;
    if (motion.motion_scale > 1 || !isfinite(cfg.lens.fov_y_rad) ||
        cfg.lens.fov_y_rad + motion.speed_fov_rad >= CAMERA_PI)
        return false;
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
