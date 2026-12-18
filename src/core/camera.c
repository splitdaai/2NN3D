/* camera.c: owns chase-boom and free-camera poses. Forward is local -Z. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "nn3d/camera.h"
#include "nn3d/id.h"
#include "physics_ray.h"

static const float CAMERA_ROUNDOFF = 8 * FLT_EPSILON;
static const double CAMERA_TURN_RAD = 6.28318530717958647693;
static const double CAMERA_CRITICAL_GAIN = 2;
static const float CAMERA_HALF = 0.5f;

/* MurmurHash3 finalization separates neighboring lattice cells. Independent salts
 * decorrelate the rotation axes from each other and from lateral movement. */
enum { CAMERA_MIX_HIGH = 16, CAMERA_MIX_LOW = 13, CAMERA_REFINEMENTS = 8 };
static const uint32_t CAMERA_MIX_FIRST = UINT32_C(0x85ebca6b);
static const uint32_t CAMERA_MIX_SECOND = UINT32_C(0xc2b2ae35);
static const uint32_t CAMERA_PITCH_SEED = UINT32_C(0x83ca4921);
static const uint32_t CAMERA_YAW_SEED = UINT32_C(0xe308d987);
static const uint32_t CAMERA_ROLL_SEED = UINT32_C(0x17f6928f);
static const double CAMERA_NOISE_PERIOD = (double)UINT32_MAX + 1;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define CAMERA_TRY(expr)                        \
    do {                                        \
        camera_status_t camera_try_s_ = (expr); \
        if (camera_try_s_ != CAMERA_OK)         \
            return camera_try_s_;               \
    } while (0)

/* The graph supplies both the camera parent and obstacle poses. It can be the
 * interpolated presentation even though the shapes belong to the simulation. */
typedef struct {
    const scene_t *scene;
    const physics_world_t *world;
    const terrain_t *terrain;
    size_t samples;
    mat4_t parent;
    vec3_t target;
    vec3_t boom;
    vec3_t right;
} camera_frame_t;

typedef struct {
    physics_ray_t arm;
    vec3_t shift;
    float guard;
    float room;
} camera_sweep_t;

/* Binds collision shapes to the simulation or presentation graph for one evaluation. */
static camera_status_t camera_bind_frame(const camera_t *camera, camera_frame_t *out,
                                         const scene_t *scene, camera_obstacles_t obstacles);

/* Build the arm and lateral axis in follow space after any timed yaw adjustment. */
static void camera_orbit(const camera_t *camera, camera_frame_t *frame);

/* Direction from the follow anchor to the vertically filtered eye, in parent space. */
static vec3_t camera_arm(const camera_frame_t *frame, float lag);

/* Returns the vertical eye offset relative to the given follow pose. */
static float camera_lag(const camera_t *camera, mat4_t parent);

/* Shortens the requested fraction of the world-space boom for bodies and terrain. */
static camera_status_t camera_find_limit(const camera_t *camera, float *limit,
                                         const camera_frame_t *frame);

/* Checks a segment up to its requested fraction. A body overlap uses fallback. */
static camera_status_t camera_probe(const camera_frame_t *frame, float *limit,
                                    physics_ray_t ray, float fallback);

/* True if all parameters required to track planar displacement are present. */
static bool camera_has_lead(camera_motion_cfg_t cfg);

/* True if the speed lens has a range, a target speed and a decay time. */
static bool camera_has_speed_fov(camera_motion_cfg_t cfg);

/* Advances only the presentation history. A failed pose update discards these changes. */
static void camera_advance(camera_t *camera, vec3_t position, const physics_world_t *world,
                           float elapsed_s);

/* Prime new filters and clear disabled channels, even on a frame with zero elapsed time. */
static void camera_prepare_motion(camera_t *camera, vec3_t position);

/* Finds the dynamic body bound to this allocation, if supplied by the caller. */
static const physics_body_t *camera_follow_body(const physics_world_t *world, nn_ref_t follow);

/* Uses planar velocity for lead, lens and yaw adjustments over a positive duration. */
static void camera_track(camera_t *camera, vec3_t delta, const physics_world_t *world,
                         float elapsed_s);

/* Follows a linearly moving height over one frame with a critically damped spring. */
static ease_spring_t camera_follow(const camera_t *camera, float to, float dt);

/* Samples four seeded, smoothly interpolated channels without consuming simulation RNG. */
static void camera_shake(camera_t *camera, float elapsed_s);

/* Smooth value noise in [-1,1] between consecutive lattice samples. */
static float camera_noise(double phase, uint32_t seed);

/* One repeatable signed lattice value in [-1,1]. */
static float camera_lattice(uint32_t cell, uint32_t seed);

/* Converts a world displacement to the rigid follow frame. */
static vec3_t camera_local_dir(mat4_t parent, vec3_t direction);

/* Aim through the smoothed target before rotating about the local camera axes. */
static quat_t camera_aim(const camera_t *camera, const camera_frame_t *frame);

/* Writes the damped chase pose without interpolating its local offsets twice. */
static camera_status_t camera_present(camera_t *camera, scene_t *scene,
                                      const camera_frame_t *frame, float fraction);

/* Refine the lateral fraction to 1/256 of the requested offset on a blocked sweep. */
static camera_status_t camera_refine_shift(const camera_frame_t *frame, float *fraction,
                                           const camera_sweep_t *sweep);

/* Checks the final sightline, easing out lateral motion as a wall becomes tangent. */
static camera_status_t camera_visible_shift(camera_t *camera, const camera_frame_t *frame,
                                            physics_ray_t arm, vec3_t shift);

/* Constrains lateral shake at the eye and along the resulting chase arm. */
static camera_status_t camera_limit_shift(camera_t *camera, const camera_frame_t *frame,
                                          vec3_t eye);

/* Tests one shift along the arm, reserving extra room near tangent contact. */
static camera_status_t camera_check_shift(const camera_frame_t *frame, bool *clear,
                                          const camera_sweep_t *sweep, float fraction);

/* Rejects a removed camera or follow node before accessing its slot. */
static camera_status_t camera_validate_binding(const camera_t *camera, const scene_t *scene);

/* Maps a scene status into CAMERA_ERR_SCENE. */
static camera_status_t camera_from_scene(scene_status_t status);

/* Maps a mat status into a camera status. */
static camera_status_t camera_from_mat(mat_status_t status);

/* Writes the chase local matrix from the boom. */
static camera_status_t camera_write_chase(camera_t *camera, scene_t *scene,
                                          const camera_frame_t *frame, float fraction);

/* Checks the terrain up to and including the eye at the requested fraction. */
static camera_status_t camera_probe_ground(float *limit, physics_ray_t ray,
                                          const terrain_t *terrain, size_t samples);

/* Set blocked for a point at or below terrain clearance. Requires both pointers.
 * A failed surface query returns CAMERA_ERR_ARG. */
static camera_status_t camera_check_ground(bool *blocked, const terrain_t *terrain,
                                           vec3_t point, float clearance_m);

/* Validate motion settings including the widest possible lens. */
static bool camera_motion_is_valid(camera_motion_cfg_t motion, float fov_y_rad);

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
    camera_frame_t frame = {0};
    camera_orbit(camera, &frame);
    return camera_write_chase(camera, scene, &frame, 1);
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

camera_status_t camera_add_yaw(camera_t *camera, float delta_px)
{
    if (!camera || !isfinite(delta_px))
        return CAMERA_ERR_ARG;
    double turn = (double)delta_px * camera->cfg.chase.yaw_per_px;
    if (turn != 0)
        camera->yaw_rad = (float)remainder(camera->yaw_rad - turn, CAMERA_TURN_RAD);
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
    camera_frame_t frame = {0};
    CAMERA_TRY(camera_bind_frame(camera, &frame, scene, obstacles));
    camera_t next = *camera;
    camera_advance(&next, mat_translation(frame.parent), obstacles.world, elapsed_s);
    camera_orbit(&next, &frame);
    float duration = camera->cfg.chase.extension_s;
    float extended = duration > 0 ? camera->extension + elapsed_s / duration : 1;
    float safe = fminf(1, extended);
    CAMERA_TRY(camera_find_limit(&next, &safe, &frame));
    next.motion.shift_m *= safe;
    CAMERA_TRY(camera_present(&next, scene, &frame, safe));
    *camera = next;
    return CAMERA_OK;
}

camera_status_t camera_clamp_chase(const camera_t *camera, scene_t *presentation,
                                   camera_obstacles_t obstacles)
{
    if (camera == NULL || presentation == NULL)
        return CAMERA_ERR_ARG;
    CAMERA_TRY(camera_validate_binding(camera, presentation));
    if (nn_ref_is_none(camera->follow))
        return CAMERA_OK;
    camera_frame_t frame = {0};
    CAMERA_TRY(camera_bind_frame(camera, &frame, presentation, obstacles));
    camera_orbit(camera, &frame);
    float safe = camera->extension;
    CAMERA_TRY(camera_find_limit(camera, &safe, &frame));
    /* A sliding side wall may clip only the shake. Vertical lag is measured against
     * the displayed parent so interpolation does not add the bump back into the eye. */
    if (safe < camera->extension || camera->motion.shift_m != 0 ||
        camera->cfg.motion.follow_hz > 0) {
        camera_t displayed = *camera;
        if (safe < camera->extension)
            displayed.motion.shift_m *= safe / camera->extension;
        CAMERA_TRY(camera_present(&displayed, presentation, &frame, safe));
        scene_update(presentation);
    }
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

camera_status_t camera_frustum(const camera_t *camera, mat_perspective_t *out, float aspect)
{
    if (!camera || !out || !isfinite(aspect) || aspect <= 0)
        return CAMERA_ERR_ARG;
    *out = (mat_perspective_t){
        .fov_y_rad = camera->cfg.lens.fov_y_rad +
                     camera->motion.fov_rad * camera->cfg.motion.motion_scale,
        .aspect = aspect,
        .near_m = camera->cfg.lens.near_m,
        .far_m = camera->cfg.lens.far_m
    };
    return CAMERA_OK;
}

camera_status_t camera_projection(const camera_t *camera, mat4_t *out_projection, float aspect)
{
    if (!out_projection)
        return CAMERA_ERR_ARG;
    mat_perspective_t frustum = {0};
    CAMERA_TRY(camera_frustum(camera, &frustum, aspect));
    return camera_from_mat(mat_perspective(out_projection, frustum));
}

static camera_status_t camera_bind_frame(const camera_t *camera, camera_frame_t *out,
                                         const scene_t *scene, camera_obstacles_t obstacles)
{
    assert(camera && out && scene);
    *out = (camera_frame_t){
        .scene = scene, .world = obstacles.world, .terrain = obstacles.terrain,
        .samples = camera->cfg.chase.terrain_samples
    };
    return camera_from_scene(scene_world(scene, &out->parent, camera->follow.slot));
}

static void camera_orbit(const camera_t *camera, camera_frame_t *frame)
{
    assert(camera && frame);
    camera_chase_t chase = camera->cfg.chase;
    frame->target = vec_make(0, chase.look_height_m, 0);
    frame->boom = camera_boom(camera->boom_rad, chase.distance_m, chase.height_m);
    frame->right = vec_make(1, 0, 0);
    if (camera->yaw_rad != 0) {
        mat4_t yaw = mat_rotate_y(camera->yaw_rad);
        frame->boom = mat_mul_dir(yaw, frame->boom);
        frame->right = mat_right(yaw);
    }
}

static float camera_lag(const camera_t *camera, mat4_t parent)
{
    assert(camera);
    if (!camera->motion.sampled || camera->cfg.motion.follow_hz == 0)
        return 0;
    return camera->motion.height.value - mat_translation(parent).y;
}

static vec3_t camera_arm(const camera_frame_t *frame, float lag)
{
    assert(frame);
    vec3_t boom = frame->boom;
    if (lag != 0)
        boom = vec_add(boom, camera_local_dir(frame->parent, vec_make(0, lag, 0)));
    return vec_sub(boom, frame->target);
}

static camera_status_t camera_find_limit(const camera_t *camera, float *limit,
                                         const camera_frame_t *frame)
{
    assert(camera && limit && frame);
    camera_chase_t chase = camera->cfg.chase;
    vec3_t arm = camera_arm(frame, camera_lag(camera, frame->parent));
    physics_ray_t ray = {
        .clearance_m = chase.clearance_m, .ignore_node = camera->follow.slot,
        .start = mat_mul_point(frame->parent, frame->target),
        .delta = mat_mul_dir(frame->parent, arm)
    };
    float length = vec_length(ray.delta);
    if (!(length > 0))
        return CAMERA_ERR_DEGENERATE;
    return camera_probe(frame, limit, ray, fminf(1, chase.min_length_m / length));
}

static camera_status_t camera_probe(const camera_frame_t *frame, float *limit,
                                    physics_ray_t ray, float fallback)
{
    assert(frame && limit);
    float bodies = 1;
    if (frame->world != NULL) {
        /* Sensors cannot block the arm, lateral shake or either displayed pose. */
        ray.ignore_triggers = true;
        physics_status_t status = physics_cast_segment_at(&bodies, frame->world, frame->scene, ray);
        if (status != PHYSICS_OK)
            return CAMERA_ERR_SCENE;
    }
    /* When already inside a body there is no clear segment. Otherwise even a wall
     * closer than min_length_m must stop the eye on its near side. */
    float body_limit = bodies == 0 ? fallback : bodies;
    *limit = fminf(*limit, body_limit);
    if (frame->terrain != NULL)
        CAMERA_TRY(camera_probe_ground(limit, ray, frame->terrain, frame->samples));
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

static bool camera_has_lead(camera_motion_cfg_t cfg)
{
    return cfg.lead_s > 0 && cfg.lead_max_m > 0 && cfg.lead_hz > 0;
}

static bool camera_has_speed_fov(camera_motion_cfg_t cfg)
{
    return cfg.full_speed_mps > 0 && cfg.fov_half_life_s > 0 && cfg.speed_fov_rad > 0;
}

static void camera_advance(camera_t *camera, vec3_t position, const physics_world_t *world,
                           float elapsed_s)
{
    assert(camera && elapsed_s >= 0);
    camera_prepare_motion(camera, position);
    camera_shake(camera, elapsed_s);
    if (elapsed_s == 0)
        return;
    camera_motion_cfg_t cfg = camera->cfg.motion;
    camera_motion_t *motion = &camera->motion;
    if (cfg.follow_hz > 0)
        motion->height = camera_follow(camera, position.y, elapsed_s);
    vec3_t delta = vec_sub(position, motion->previous_m);
    motion->previous_m = position;
    if (camera_has_lead(cfg) || camera_has_speed_fov(cfg) || camera->cfg.chase.recentre_rad_s > 0)
        camera_track(camera, delta, world, elapsed_s);
}

static void camera_prepare_motion(camera_t *camera, vec3_t position)
{
    assert(camera);
    camera_motion_cfg_t cfg = camera->cfg.motion;
    camera_motion_t *motion = &camera->motion;
    bool lead = camera_has_lead(cfg);
    bool fov = camera_has_speed_fov(cfg);
    if (!motion->sampled || cfg.follow_hz == 0) {
        motion->height = (ease_spring_t){ .value = position.y };
        motion->previous_m.y = position.y;
    }
    /* An untimed refresh must retain the shared planar sample for any active filter. */
    if (!motion->sampled || (!lead && !fov && camera->cfg.chase.recentre_rad_s == 0)) {
        motion->previous_m.x = position.x;
        motion->previous_m.z = position.z;
    }
    motion->sampled = true;
    if (!lead)
        motion->lead = (ease_spring_vec_t){0};
    if (!fov)
        motion->fov_rad = 0;
}

static void camera_track(camera_t *camera, vec3_t delta, const physics_world_t *world,
                         float elapsed_s)
{
    assert(camera && elapsed_s > 0);
    camera_motion_cfg_t cfg = camera->cfg.motion;
    camera_motion_t *motion = &camera->motion;
    /* Fixed-step poses can repeat for several display frames. Differencing them would
     * alternate between zero and a burst that saturates the lead and lens limits. */
    const physics_body_t *body = camera_follow_body(world, camera->follow);
    double vx = body ? body->velocity_mps.x : (double)delta.x / elapsed_s;
    double vz = body ? body->velocity_mps.z : (double)delta.z / elapsed_s;
    double speed = hypot(vx, vz);
    camera_chase_t chase = camera->cfg.chase;
    if (chase.recentre_rad_s > 0 && speed > 0 && speed >= chase.recentre_min_mps) {
        /* Input already wraps the offset to the shorter arc behind the follow node. */
        double step = (double)chase.recentre_rad_s * elapsed_s;
        if (step >= fabsf(camera->yaw_rad))
            camera->yaw_rad = 0;
        else
            camera->yaw_rad -= copysignf((float)step, camera->yaw_rad);
    }
    if (camera_has_lead(cfg)) {
        double length = fmin(speed * cfg.lead_s, cfg.lead_max_m);
        double scale = speed > 0 ? length / speed : 0;
        vec3_t goal = vec_make((float)(vx * scale), 0, (float)(vz * scale));
        const ease_spring_tuning_t tuning = { .frequency_hz = cfg.lead_hz, .damping_ratio = 1 };
        motion->lead = ease_spring_vec(motion->lead, goal, tuning, elapsed_s);
    }
    if (camera_has_speed_fov(cfg)) {
        float goal = cfg.speed_fov_rad * (float)fmin(1, speed / cfg.full_speed_mps);
        motion->fov_rad = ease_damp(motion->fov_rad, goal, cfg.fov_half_life_s, elapsed_s);
    }
}

static ease_spring_t camera_follow(const camera_t *camera, float to, float dt)
{
    assert(camera && camera->cfg.motion.follow_hz > 0 && dt > 0);
    ease_spring_t spring = camera->motion.height;
    float from = camera->motion.previous_m.y;
    float hz = camera->cfg.motion.follow_hz;
    const ease_spring_tuning_t tuning = { .frequency_hz = hz, .damping_ratio = 1 };
    spring = ease_spring(spring, from, tuning, dt);
    if (from == to)
        return spring;
    /* Add the exact response to a ramp from zero to (to - from). Using the final height
     * for the entire frame would advance a climbing target by half a frame on average. */
    double h = CAMERA_TURN_RAD * hz * dt;
    double tail = exp(-h);
    double rise = -expm1(-h);
    double delta = (double)to - from;
    spring.value += (float)(delta * (1 + tail - CAMERA_CRITICAL_GAIN * rise / h));
    spring.velocity += (float)(delta * (rise - h * tail) / dt);
    return spring;
}

static float camera_lattice(uint32_t cell, uint32_t seed)
{
    uint32_t value = cell ^ seed;
    value = (value ^ (value >> CAMERA_MIX_HIGH)) * CAMERA_MIX_FIRST;
    value = (value ^ (value >> CAMERA_MIX_LOW)) * CAMERA_MIX_SECOND;
    value ^= value >> CAMERA_MIX_HIGH;
    return (float)(value / (CAMERA_HALF * (double)UINT32_MAX) - 1);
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
    assert(camera && elapsed_s >= 0);
    camera_motion_cfg_t cfg = camera->cfg.motion;
    camera_motion_t *motion = &camera->motion;
    motion->angles_rad = vec_zero();
    motion->shift_m = 0;
    if (cfg.decay_s <= 0)
        return;
    motion->trauma = fmax(0, motion->trauma - (double)elapsed_s / cfg.decay_s);
    if (cfg.shake_hz <= 0)
        return;
    double cycles = (double)elapsed_s * cfg.shake_hz;
    motion->phase = fmod(motion->phase + cycles, CAMERA_NOISE_PERIOD);
    float strength = (float)(motion->trauma * motion->trauma) * cfg.motion_scale;
    if (strength == 0)
        return;
    vec3_t noise = vec_make(camera_noise(motion->phase, cfg.seed ^ CAMERA_PITCH_SEED),
                            camera_noise(motion->phase, cfg.seed ^ CAMERA_YAW_SEED),
                            camera_noise(motion->phase, cfg.seed ^ CAMERA_ROLL_SEED));
    motion->angles_rad = vec_scale(noise, cfg.shake_rad * strength);
    motion->shift_m = camera_noise(motion->phase, cfg.seed) * (cfg.shake_m * strength);
}

static camera_status_t camera_limit_shift(camera_t *camera, const camera_frame_t *frame,
                                          vec3_t eye)
{
    assert(camera && frame);
    mat4_t parent = frame->parent;
    camera_chase_t chase = camera->cfg.chase;
    vec3_t shift = mat_mul_dir(parent, vec_scale(frame->right, camera->motion.shift_m));
    physics_ray_t arm = { .start = mat_mul_point(parent, frame->target),
                          .delta = mat_mul_dir(parent, vec_sub(eye, frame->target)),
                          .clearance_m = chase.clearance_m, .ignore_node = camera->follow.slot };
    /* A retracted eye can round to either side of a wall. Move just the lateral cast
     * a few ulps back along the boom so outward motion starts clear of that contact. */
    vec3_t tip = mat_mul_point(parent, eye);
    float length = vec_length(arm.delta);
    float distance = CAMERA_ROUNDOFF * fmaxf(1, vec_length(tip));
    vec3_t inset = length > distance ? vec_scale(arm.delta, distance / length) : arm.delta;
    physics_ray_t sweep = arm;
    sweep.start = vec_sub(tip, inset);
    sweep.delta = shift;
    float safe = 1;
    CAMERA_TRY(camera_probe(frame, &safe, sweep, 0));
    camera->motion.shift_m *= safe;
    if (camera->motion.shift_m == 0)
        return CAMERA_OK;
    return camera_visible_shift(camera, frame, arm, vec_scale(shift, safe));
}

static camera_status_t camera_visible_shift(camera_t *camera, const camera_frame_t *frame,
                                            physics_ray_t arm, vec3_t shift)
{
    assert(camera && frame && camera->motion.shift_m != 0);
    vec3_t span = arm.delta;
    float width = fabsf(camera->motion.shift_m);
    /* At a wall a tiny turn can change tangent shake from fully allowed to blocked.
     * Reserve axial room proportional to the squared lateral deflection. For a shift
     * d and boom length L, the plane through the shifted eye perpendicular to the
     * new arm crosses the old axis d*d/L beyond its tip. Test at most one extra arm. */
    float ratio = width / fmaxf(width, vec_length(span));
    float guard = fmaxf(CAMERA_ROUNDOFF, ratio * ratio);
    physics_ray_t ray = arm;
    ray.delta = vec_scale(span, 1 + guard);
    float beyond = 1;
    CAMERA_TRY(camera_probe(frame, &beyond, ray, 0));
    camera_sweep_t sweep = { .arm = arm, .shift = shift, .guard = guard,
                             .room = beyond * (1 + guard) - 1 };

    float clear = 0;
    CAMERA_TRY(camera_refine_shift(frame, &clear, &sweep));
    camera->motion.shift_m *= clear;
    return CAMERA_OK;
}

static camera_status_t camera_refine_shift(const camera_frame_t *frame, float *fraction,
                                           const camera_sweep_t *sweep)
{
    assert(frame && fraction && sweep);
    /* A clear lateral cast can still leave a corner between the anchor and the new eye. */
    float clear = 0;
    float limit = 1;
    for (size_t i = 0; i <= CAMERA_REFINEMENTS && clear < limit; i++) {
        float probe = i == 0 ? limit : (clear + limit) * CAMERA_HALF;
        bool clear_path = false;
        CAMERA_TRY(camera_check_shift(frame, &clear_path, sweep, probe));
        if (!clear_path)
            limit = probe;
        else
            clear = probe;
    }
    *fraction = clear;
    return CAMERA_OK;
}

static camera_status_t camera_check_shift(const camera_frame_t *frame, bool *clear,
                                          const camera_sweep_t *sweep, float fraction)
{
    assert(frame && clear && sweep);
    physics_ray_t ray = sweep->arm;
    ray.delta = vec_add(ray.delta, vec_scale(sweep->shift, fraction));
    float safe = 1;
    CAMERA_TRY(camera_probe(frame, &safe, ray, 0));
    float extra = fmaxf(CAMERA_ROUNDOFF, sweep->guard * fraction * fraction);
    /* Recasting a surface contact can round the hit fraction one epsilon below one. */
    if (safe >= 1 - FLT_EPSILON && extra > sweep->room + FLT_EPSILON) {
        ray.delta = vec_add(ray.delta, vec_scale(sweep->arm.delta, extra));
        safe = 1;
        CAMERA_TRY(camera_probe(frame, &safe, ray, 0));
    }
    *clear = safe >= 1 - FLT_EPSILON;
    return CAMERA_OK;
}

static quat_t camera_aim(const camera_t *camera, const camera_frame_t *frame)
{
    assert(camera && frame);
    const camera_motion_t *motion = &camera->motion;
    vec3_t lead = camera_local_dir(frame->parent, motion->lead.value);
    /* The target shares the eye's filtered lift. A jump cannot tip the horizon. */
    vec3_t forward = vec_sub(vec_add(frame->target, lead), frame->boom);
    if (vec_length(forward) == 0)
        forward = vec_sub(frame->target, frame->boom);
    quat_t aim = quat_from_euler(camera_euler_from_forward(forward));
    return quat_mul(aim, quat_from_euler(motion->angles_rad));
}

static camera_status_t camera_present(camera_t *camera, scene_t *scene,
                                      const camera_frame_t *frame, float fraction)
{
    assert(camera && scene && frame);
    camera_motion_t *motion = &camera->motion;
    float lag = camera_lag(camera, frame->parent);
    if (lag == 0 && motion->shift_m == 0 && vec_near(motion->angles_rad, vec_zero(), 0) &&
        vec_near(motion->lead.value, vec_zero(), 0))
        return camera_write_chase(camera, scene, frame, fraction);

    vec3_t arm = camera_arm(frame, lag);
    vec3_t eye = vec_add(frame->target, vec_scale(arm, fraction));
    if (motion->shift_m != 0) {
        if (frame->world != NULL || frame->terrain != NULL)
            CAMERA_TRY(camera_limit_shift(camera, frame, eye));
        eye = vec_add(eye, vec_scale(frame->right, motion->shift_m));
    }
    quat_t rotation = camera_aim(camera, frame);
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

static camera_status_t camera_write_chase(camera_t *camera, scene_t *scene,
                                          const camera_frame_t *frame, float fraction)
{
    assert(camera && scene && frame);
    vec3_t boom = frame->boom;
    vec3_t target = frame->target;
    mat4_t local = mat_identity();

    assert(!nn_ref_is_none(camera->node));
    CAMERA_TRY(camera_from_mat(mat_camera_world(&local, boom, target, vec_up())));
    vec3_t eye = vec_add(target, vec_scale(vec_sub(boom, target), fraction));
    local = mat_mul(mat_translate(vec_sub(eye, boom)), local);
    CAMERA_TRY(camera_from_scene(scene_set_local(scene, camera->node.slot, local)));
    camera->extension = fraction;
    return CAMERA_OK;
}

static bool camera_motion_is_valid(camera_motion_cfg_t motion, float fov_y_rad)
{
    const float values[] = { motion.motion_scale, motion.decay_s, motion.shake_hz, motion.shake_rad,
                       motion.shake_m, motion.lead_s, motion.lead_max_m, motion.lead_hz,
                       motion.follow_hz, motion.speed_fov_rad, motion.full_speed_mps,
                       motion.fov_half_life_s };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        if (!isfinite(values[i]) || values[i] < 0)
            return false;
    }
    return motion.motion_scale <= 1 && isfinite(fov_y_rad) &&
           fov_y_rad + motion.speed_fov_rad < MAT_PI;
}

static bool camera_cfg_is_valid(camera_cfg_t cfg)
{
    if (!camera_motion_is_valid(cfg.motion, cfg.lens.fov_y_rad))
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
    if (!isfinite(cfg.chase.yaw_per_px) || cfg.chase.yaw_per_px < 0 ||
        !isfinite(cfg.chase.recentre_rad_s) || cfg.chase.recentre_rad_s < 0 ||
        !isfinite(cfg.chase.recentre_min_mps) || cfg.chase.recentre_min_mps < 0)
        return false;
    return cfg.chase.terrain_samples > 0 && cfg.chase.boom_min_rad <= cfg.chase.boom_max_rad;
}

static camera_status_t camera_probe_ground(float *limit, physics_ray_t ray,
                                          const terrain_t *terrain, size_t samples)
{
    assert(limit != NULL && terrain != NULL && samples > 0);
    bool blocked = false;
    CAMERA_TRY(camera_check_ground(&blocked, terrain, ray.start, ray.clearance_m));
    if (blocked) {
        *limit = 0;
        return CAMERA_OK;
    }
    /* A wall or a recovering boom can put the eye between full-length probes. */
    for (size_t idx = 0; idx < samples; idx++) {
        float fraction = fminf(*limit, (float)(idx + 1) / (float)samples);
        vec3_t point = vec_add(ray.start, vec_scale(ray.delta, fraction));
        CAMERA_TRY(camera_check_ground(&blocked, terrain, point, ray.clearance_m));
        if (blocked) {
            *limit = (float)idx / (float)samples;
            break;
        }
        if (fraction >= *limit)
            break;
    }
    return CAMERA_OK;
}

static camera_status_t camera_check_ground(bool *blocked, const terrain_t *terrain,
                                           vec3_t point, float clearance_m)
{
    assert(blocked && terrain);
    float height = 0;
    terrain_status_t status = terrain_surface_height(terrain, &height, point.x, point.z);
    if (status != TERRAIN_OK)
        return CAMERA_ERR_ARG;
    *blocked = point.y <= height + clearance_m;
    return CAMERA_OK;
}
