/* camera_forecast.c: forecast short rigid camera paths for speculative work only. */
#include <assert.h>
#include <math.h>

#include "nn3d/camera.h"
#include "nn3d/quat.h"

enum { CAMERA_BOTTOM = MAT_ORDER - 1 };
static const float CAMERA_MAX_TURN_RAD = 0.5f;
static const float CAMERA_MAX_STEP_M = 12;
static const float CAMERA_MAX_LEAD_M = 24;
static const float CAMERA_MAX_LEAD_RAD = 1;
static const float CAMERA_MAX_LEAD_S = 0.5f;
static const float CAMERA_HALF = 0.5f;
static const float CAMERA_BASIS_ERROR = 0.0001f;
static const uint64_t CAMERA_MAX_GAP_NS = 250000000;
static const float CAMERA_NS_PER_S = 1000000000;

typedef struct {
    vec3_t travel;
    vec3_t axis;
    float angle_rad;
} camera_delta_t;

/* True for a finite, right-handed camera frame with no scale or perspective. */
static bool camera_is_pose(mat4_t pose);

/* Extract the shortest relative rotation from the two world bases. */
static camera_delta_t camera_difference(mat4_t previous, mat4_t current);

/* Drop discontinuities. Limit each predicted excursion independently of sample rate. */
static bool camera_limit_motion(camera_delta_t *motion, float steps);

/* Advance rotation around the eye, keeping translation in world space. */
static mat4_t camera_extrapolate(mat4_t world, camera_delta_t lead, float fraction);

camera_status_t camera_forecast(camera_forecast_t *path, mat4_t world, uint64_t now_ns,
                                float horizon_s)
{
    if (!path)
        return CAMERA_ERR_ARG;
    path->count = 0;
    if (!camera_is_pose(world) || !(horizon_s > 0 && horizon_s <= CAMERA_MAX_LEAD_S)) {
        path->primed = false;
        return CAMERA_ERR_ARG;
    }
    bool continuous = path->primed && now_ns > path->last_ns;
    uint64_t gap_ns = continuous ? now_ns - path->last_ns : 0;
    mat4_t previous = path->previous;
    path->previous = world;
    path->last_ns = now_ns;
    path->primed = true;
    if (!gap_ns || gap_ns > CAMERA_MAX_GAP_NS)
        return CAMERA_OK;
    camera_delta_t lead = camera_difference(previous, world);
    if (!camera_limit_motion(&lead, horizon_s * CAMERA_NS_PER_S / (float)gap_ns))
        return CAMERA_OK;
    for (size_t i = 0; i < CAMERA_FORECAST_VIEWS; ++i) {
        float fraction = (float)(i + 1) / (float)CAMERA_FORECAST_VIEWS;
        mat4_t sample = camera_extrapolate(world, lead, fraction);
        if (!camera_is_pose(sample) || mat_rigid_inverse(&path->views[i], sample) != MAT_OK ||
            !camera_is_pose(path->views[i]))
            return CAMERA_ERR_DEGENERATE;
    }
    path->count = CAMERA_FORECAST_VIEWS;
    return CAMERA_OK;
}

static bool camera_is_pose(mat4_t pose)
{
    for (size_t i = 0; i < MAT_FLOATS; ++i) {
        if (!isfinite(pose.m[i]))
            return false;
    }
    for (size_t i = 0; i < CAMERA_BOTTOM; ++i) {
        if (pose.m[i * MAT_ORDER + CAMERA_BOTTOM] != 0)
            return false;
    }
    vec3_t right = mat_right(pose);
    vec3_t up = mat_up_axis(pose);
    return pose.m[MAT_FLOATS - 1] == 1 &&
           fabsf(vec_length(right) - 1) <= CAMERA_BASIS_ERROR &&
           fabsf(vec_length(up) - 1) <= CAMERA_BASIS_ERROR &&
           fabsf(vec_dot(right, up)) <= CAMERA_BASIS_ERROR &&
           vec_near(vec_cross(up, right), mat_forward(pose), CAMERA_BASIS_ERROR);
}

static camera_delta_t camera_difference(mat4_t previous, mat4_t current)
{
    assert(camera_is_pose(previous));
    assert(camera_is_pose(current));
    /* Sum of cross products is twice sin(angle) times the world rotation axis.
     * The trace minus one is twice cos(angle), including turns through the yaw seam. */
    vec3_t axis = vec_cross(mat_right(previous), mat_right(current));
    axis = vec_add(axis, vec_cross(mat_up_axis(previous), mat_up_axis(current)));
    axis = vec_add(axis, vec_cross(mat_forward(previous), mat_forward(current)));
    float trace = vec_dot(mat_right(previous), mat_right(current)) +
                  vec_dot(mat_up_axis(previous), mat_up_axis(current)) +
                  vec_dot(mat_forward(previous), mat_forward(current));
    return (camera_delta_t){
        .travel = vec_sub(mat_translation(current), mat_translation(previous)),
        .axis = vec_normalize(axis), .angle_rad = atan2f(vec_length(axis), trace - 1)
    };
}

static bool camera_limit_motion(camera_delta_t *motion, float steps)
{
    assert(motion && steps > 0);
    float distance = vec_length(motion->travel);
    if (distance > CAMERA_MAX_STEP_M || motion->angle_rad > CAMERA_MAX_TURN_RAD)
        return false;
    if (vec_length(motion->axis) == 0)
        motion->angle_rad = 0;
    if (distance == 0 && motion->angle_rad == 0)
        return false;
    if (distance > 0)
        motion->travel = vec_scale(motion->travel, fminf(steps, CAMERA_MAX_LEAD_M / distance));
    motion->angle_rad = fminf(CAMERA_MAX_LEAD_RAD, motion->angle_rad * steps);
    return true;
}

static mat4_t camera_extrapolate(mat4_t world, camera_delta_t lead, float fraction)
{
    assert(fraction > 0 && fraction <= 1);
    assert(camera_is_pose(world));
    float half = lead.angle_rad * fraction * CAMERA_HALF;
    quat_t rotation = {.imaginary = vec_scale(lead.axis, sinf(half)), .w = cosf(half)};
    vec3_t eye = vec_add(mat_translation(world), vec_scale(lead.travel, fraction));
    return mat_replace_translation(mat_mul(quat_matrix(rotation), world), eye);
}
