/* wheel.c: fit a visual chassis and its wheels without moving the physics root. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "nn3d/wheel.h"

static const float WHEEL_HALF = 0.5f;
static const vec3_t WHEEL_UNIT = { .x = 1, .y = 1, .z = 1 };

typedef struct {
    size_t slot;
    vec3_t position;
    vec3_t euler;
} wheel_pose_t;

typedef struct {
    wheel_motion_t motion;
    bool reset;
    mat4_t anchor;
    wheel_pose_t body;
    wheel_pose_t wheels[WHEEL_MAX_COUNT];
} wheel_frame_t;

/* Validate and stage every pose before publishing the requested interpolation samples. */
static wheel_status_t wheel_update(scene_t *scene, const terrain_t *terrain,
                                   const wheel_rig_t *rig, wheel_frame_t *frame);

/* Check all quantities before sampling or modifying the graph. */
static bool wheel_is_valid(const wheel_rig_t *rig, wheel_motion_t motion);

/* Resolve the complete rig and require separate, editable pivot nodes. */
static bool wheel_resolve(const scene_t *scene, wheel_frame_t *frame, const wheel_rig_t *rig);

/* Compute the vertical displacement needed at each neutral hub in this frame. */
static bool wheel_sample(const terrain_t *terrain, float *lift, const wheel_rig_t *rig,
                         mat4_t transform);

/* Fit the two ground slopes in horizontal anchor space. */
static vec3_t wheel_tilt(const wheel_rig_t *rig, const float *lift);

/* Resample the tilted footprint, then absorb uneven ground with local travel. */
static bool wheel_fit(const terrain_t *terrain, wheel_frame_t *frame, const wheel_rig_t *rig);

/* Compose forward spin about X with the wheel's individual steering yaw. */
static vec3_t wheel_angles(const wheel_cfg_t *wheel, float wheelbase, wheel_motion_t motion);

/* Write one resolved pose. A reset replaces the previous sample as well. */
static bool wheel_apply(scene_t *scene, const wheel_pose_t *pose, bool reset);

wheel_status_t wheel_rig_step(scene_t *scene, const terrain_t *terrain,
                              const wheel_rig_t *rig, wheel_motion_t motion)
{
    wheel_frame_t frame = { .motion = motion };
    return wheel_update(scene, terrain, rig, &frame);
}

wheel_status_t wheel_rig_reset(scene_t *scene, const terrain_t *terrain,
                               const wheel_rig_t *rig, wheel_motion_t motion)
{
    wheel_frame_t frame = { .motion = motion, .reset = true };
    return wheel_update(scene, terrain, rig, &frame);
}

static wheel_status_t wheel_update(scene_t *scene, const terrain_t *terrain,
                                   const wheel_rig_t *rig, wheel_frame_t *frame)
{
    assert(frame);
    wheel_motion_t motion = frame->motion;
    if (!scene || !terrain || !wheel_is_valid(rig, motion))
        return WHEEL_ERR_ARG;
    if (!wheel_resolve(scene, frame, rig))
        return WHEEL_ERR_SCENE;
    if (!motion.airborne && !wheel_fit(terrain, frame, rig))
        return WHEEL_ERR_TERRAIN;
    for (size_t i = 0; i < rig->count; ++i) {
        wheel_pose_t *pose = &frame->wheels[i];
        if (motion.airborne)
            pose->position = rig->wheels[i].hub_m;
        pose->euler = wheel_angles(&rig->wheels[i], rig->wheelbase_m, motion);
        if (!isfinite(pose->position.y) || !isfinite(pose->euler.x))
            return WHEEL_ERR_ARG;
    }
    if (!wheel_apply(scene, &frame->body, frame->reset))
        return WHEEL_ERR_SCENE;
    for (size_t i = 0; i < rig->count; ++i) {
        if (!wheel_apply(scene, &frame->wheels[i], frame->reset))
            return WHEEL_ERR_SCENE;
    }
    return WHEEL_OK;
}

static bool wheel_is_valid(const wheel_rig_t *rig, wheel_motion_t motion)
{
    const float right_angle = MAT_PI * WHEEL_HALF;
    if (!rig || !rig->count || rig->count > WHEEL_MAX_COUNT ||
        !isfinite(rig->wheelbase_m) || rig->wheelbase_m <= 0 ||
        !(rig->pitch_limit_rad >= 0 && rig->pitch_limit_rad < right_angle) ||
        !(rig->roll_limit_rad >= 0 && rig->roll_limit_rad < right_angle) ||
        !(fabsf(motion.steer_rad) < right_angle) || !isfinite(motion.distance_m))
        return false;
    for (size_t i = 0; i < rig->count; ++i) {
        const wheel_cfg_t *wheel = &rig->wheels[i];
        vec3_t hub = wheel->hub_m;
        if (!isfinite(hub.x) || !isfinite(hub.y) || !isfinite(hub.z) ||
            !isfinite(wheel->radius_m) || wheel->radius_m <= 0 ||
            !isfinite(wheel->travel_m) || wheel->travel_m < 0)
            return false;
    }
    return true;
}

static bool wheel_resolve(const scene_t *scene, wheel_frame_t *frame, const wheel_rig_t *rig)
{
    assert(scene && frame && rig);
    size_t root;
    if (scene_resolve_ref(scene, &root, rig->anchor) != SCENE_OK ||
        scene_resolve_ref(scene, &frame->body.slot, rig->body) != SCENE_OK)
        return false;
    const scene_node_t *anchor = &scene->nodes[root];
    const scene_node_t *body = &scene->nodes[frame->body.slot];
    if (anchor->parent != NN_NONE || body->parent != root ||
        anchor->pose != SCENE_POSE_TRS || body->pose != SCENE_POSE_TRS ||
        !vec_near(anchor->scale, WHEEL_UNIT, 0) || !vec_near(body->scale, WHEEL_UNIT, 0) ||
        anchor->rotation.imaginary.x != 0 || anchor->rotation.imaginary.z != 0)
        return false;
    frame->anchor = quat_matrix_trs(anchor->position, anchor->rotation, WHEEL_UNIT);
    for (size_t i = 0; i < rig->count; ++i) {
        size_t slot;
        if (scene_resolve_ref(scene, &slot, rig->wheels[i].node) != SCENE_OK ||
            scene->nodes[slot].parent != frame->body.slot ||
            scene->nodes[slot].pose != SCENE_POSE_TRS)
            return false;
        for (size_t j = 0; j < i; ++j) {
            if (frame->wheels[j].slot == slot)
                return false;
        }
        frame->wheels[i].slot = slot;
    }
    return true;
}

static bool wheel_sample(const terrain_t *terrain, float *lift, const wheel_rig_t *rig,
                         mat4_t transform)
{
    assert(terrain && lift && rig);
    for (size_t i = 0; i < rig->count; ++i) {
        const wheel_cfg_t *wheel = &rig->wheels[i];
        vec3_t hub = mat_mul_point(transform, wheel->hub_m);
        float height;
        if (terrain_surface_height(terrain, &height, hub.x, hub.z) != TERRAIN_OK)
            return false;
        lift[i] = height + wheel->radius_m - hub.y;
        if (!isfinite(lift[i]))
            return false;
    }
    return true;
}

static vec3_t wheel_tilt(const wheel_rig_t *rig, const float *lift)
{
    assert(rig && lift);
    /* Pair differences eliminate the intercept of y = a*x + b*z + c. */
    double xx = 0, xz = 0, zz = 0, xy = 0, zy = 0;
    for (size_t i = 0; i < rig->count; ++i) {
        vec3_t p = rig->wheels[i].hub_m;
        for (size_t j = 0; j < i; ++j) {
            vec3_t q = rig->wheels[j].hub_m;
            double x = (double)p.x - q.x;
            double z = (double)p.z - q.z;
            double y = (double)lift[i] - lift[j];
            xx += x * x;
            xz += x * z;
            zz += z * z;
            xy += x * y;
            zy += z * y;
        }
    }
    double span = xx + zz;
    double det = xx * zz - xz * xz;
    /* Collinear hubs measure only the slope along their common axis. */
    if (span == 0)
        return vec_zero();
    bool plane = det > DBL_EPSILON * span * span;
    double a = plane ? (xy * zz - zy * xz) / det : xy / span;
    double b = plane ? (zy * xx - xy * xz) / det : zy / span;
    float pitch = vec_clampf((float)-atan(b), -rig->pitch_limit_rad, rig->pitch_limit_rad);
    float roll = (float)atan(a * cos(pitch));
    return vec_make(pitch, 0, vec_clampf(roll, -rig->roll_limit_rad, rig->roll_limit_rad));
}

static bool wheel_fit(const terrain_t *terrain, wheel_frame_t *frame, const wheel_rig_t *rig)
{
    assert(terrain && frame && rig && rig->count);
    float lift[WHEEL_MAX_COUNT];
    if (!wheel_sample(terrain, lift, rig, frame->anchor))
        return false;
    frame->body.euler = wheel_tilt(rig, lift);
    mat4_t tilt = mat_from_trs(vec_zero(), frame->body.euler, WHEEL_UNIT);
    if (!wheel_sample(terrain, lift, rig, mat_mul(frame->anchor, tilt)))
        return false;
    double sum = 0;
    for (size_t i = 0; i < rig->count; ++i)
        sum += lift[i];
    float mean = (float)(sum / (double)rig->count);
    frame->body.position = vec_make(0, mean, 0);
    float vertical = mat_up_axis(tilt).y;
    for (size_t i = 0; i < rig->count; ++i) {
        const wheel_cfg_t *wheel = &rig->wheels[i];
        float offset = (lift[i] - mean) / vertical;
        float travel = vec_clampf(offset, -wheel->travel_m, wheel->travel_m);
        frame->wheels[i].position = vec_add(wheel->hub_m, vec_make(0, travel, 0));
    }
    return true;
}

static vec3_t wheel_angles(const wheel_cfg_t *wheel, float wheelbase, wheel_motion_t motion)
{
    assert(wheel && wheel->radius_m > 0 && wheelbase > 0);
    float spin = -motion.distance_m / wheel->radius_m;
    if (!wheel->steers)
        return vec_make(spin, 0, 0);
    /* Ackermann: each steering axle points at the common turn centre. */
    double sine = sin(motion.steer_rad);
    double side = wheelbase * cos(motion.steer_rad) + wheel->hub_m.x * sine;
    return vec_make(spin, (float)atan2(wheelbase * sine, side), 0);
}

static bool wheel_apply(scene_t *scene, const wheel_pose_t *pose, bool reset)
{
    assert(scene && pose);
    if (reset)
        return scene_set_position_immediate(scene, pose->slot, pose->position) == SCENE_OK &&
               scene_set_euler_immediate(scene, pose->slot, pose->euler) == SCENE_OK;
    return scene_set_position(scene, pose->slot, pose->position) == SCENE_OK &&
           scene_set_euler(scene, pose->slot, pose->euler) == SCENE_OK;
}
