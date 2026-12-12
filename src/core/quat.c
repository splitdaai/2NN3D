/* quat.c: composes unit rotations in the engine's right-handed frame. */

#include <assert.h>
#include <math.h>

#include "nn3d/quat.h"

static const float QUAT_REVERSE = -1.0f;
static const float QUAT_HALF = 0.5f;
static const float QUAT_DOUBLE = 2.0f;
static const float QUAT_POLE_EPS = 0.000001f;

/* Forms a quaternion about a unit axis. */
static quat_t quat_axis_angle(vec3_t axis, float radians);

quat_status_t quat_normalize(quat_t *out, quat_t rotation)
{
    if (out == NULL)
        return QUAT_ERR_ARG;
    float length = hypotf(hypotf(rotation.imaginary.x, rotation.imaginary.y),
                          hypotf(rotation.imaginary.z, rotation.w));
    if (!(length > 0) || !isfinite(length))
        return QUAT_ERR_ARG;
    rotation.imaginary = vec_make(rotation.imaginary.x / length, rotation.imaginary.y / length,
                             rotation.imaginary.z / length);
    rotation.w /= length;
    *out = rotation;
    return QUAT_OK;
}

quat_t quat_identity(void)
{
    return (quat_t){ .w = 1.0f };
}

quat_t quat_mul(quat_t left, quat_t right)
{
    vec3_t sum = vec_add(vec_scale(left.imaginary, right.w), vec_scale(right.imaginary, left.w));
    return (quat_t){
        .imaginary = vec_add(sum, vec_cross(left.imaginary, right.imaginary)),
        .w = left.w * right.w - vec_dot(left.imaginary, right.imaginary)
    };
}

quat_t quat_nlerp(quat_t previous, quat_t current, float alpha)
{
    assert(alpha >= 0 && alpha <= 1);
    float dot = vec_dot(previous.imaginary, current.imaginary) + previous.w * current.w;
    float weight = dot < 0 ? -alpha : alpha;
    vec3_t axis = vec_add(vec_scale(previous.imaginary, 1 - alpha),
                          vec_scale(current.imaginary, weight));
    float w = previous.w * (1 - alpha) + current.w * weight;
    float length = sqrtf(vec_dot(axis, axis) + w * w);
    assert(length > 0);
    return (quat_t){ .imaginary = vec_scale(axis, 1 / length), .w = w / length };
}

quat_t quat_from_euler(vec3_t radians)
{
    quat_t yaw = quat_axis_angle(vec_up(), radians.y);
    quat_t pitch = quat_axis_angle(vec_make(1, 0, 0), radians.x);
    quat_t roll = quat_axis_angle(vec_make(0, 0, 1), radians.z);
    return quat_mul(yaw, quat_mul(pitch, roll));
}

vec3_t quat_euler(quat_t rotation)
{
    mat4_t matrix = quat_matrix(rotation);
    vec3_t back = vec_scale(mat_forward(matrix), QUAT_REVERSE);
    vec3_t right = mat_right(matrix);
    float horizontal = hypotf(back.x, back.z);
    float pitch = atan2f(-back.y, horizontal);
    if (horizontal < QUAT_POLE_EPS)
        return vec_make(pitch, atan2f(-right.z, right.x), 0);
    return vec_make(pitch, atan2f(back.x, back.z), atan2f(right.y, mat_up_axis(matrix).y));
}

mat4_t quat_matrix(quat_t rotation)
{
    /* Expand the three rotated basis vectors once, sharing the cross products. */
    vec3_t v = rotation.imaginary;
    float x = QUAT_DOUBLE * v.x;
    float y = QUAT_DOUBLE * v.y;
    float z = QUAT_DOUBLE * v.z;
    float xx = x * v.x;
    float yy = y * v.y;
    float zz = z * v.z;
    float xy = x * v.y;
    float xz = x * v.z;
    float yz = y * v.z;
    float wx = x * rotation.w;
    float wy = y * rotation.w;
    float wz = z * rotation.w;
    return (mat4_t){ .m = {
        1 - (yy + zz), xy + wz, xz - wy, 0,
        xy - wz, 1 - (xx + zz), yz + wx, 0,
        xz + wy, yz - wx, 1 - (xx + yy), 0,
        0, 0, 0, 1
    }};
}

static quat_t quat_axis_angle(vec3_t axis, float radians)
{
    float half = radians * QUAT_HALF;
    return (quat_t){ .imaginary = vec_scale(axis, sinf(half)), .w = cosf(half) };
}
