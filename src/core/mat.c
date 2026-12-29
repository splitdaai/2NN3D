/* mat.c: owns column-major 4x4 transforms for the Y-up, -Z-forward frame. */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#include "nn3d/mat.h"

enum {
    MAT_AXIS = 3,
    MAT_CLIP_Z = 2,
    MAT_CLIP_W = 3,
    MAT_PLANE_SIDES = 2,
    MAT_NEAR_PLANE = MAT_CLIP_Z * MAT_PLANE_SIDES
};

const float MAT_PI = 3.14159265358979323846f;
static const float MAT_PLANE_SIGNS[MAT_PLANE_SIDES] = {1.0f, -1.0f};

static const float MAT_LENGTH_MIN = 0.000001f;
static const float MAT_DET_MIN = 0.000001f;
static const float MAT_UNIT_EPS = 0.01f;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define MAT_TRY(expr)                         \
    do {                                      \
        mat_status_t mat_try_s_ = (expr);     \
        if (mat_try_s_ != MAT_OK)             \
            return mat_try_s_;                \
    } while (0)

typedef struct {
    float a00;
    float a01;
    float a02;
    float a10;
    float a11;
    float a12;
    float a20;
    float a21;
    float a22;
} mat_linear_t;

/* Element (row, col). Column-major. */
static float mat_elem(mat4_t m, size_t row, size_t col);

/* Writes element (row, col). */
static void mat_put(mat4_t *m, size_t row, size_t col, float value);

/* Writes one column's xyz. Leaves the w row untouched. */
static void mat_put_axis(mat4_t *m, size_t col, vec3_t axis);

/* Dot of row `row` in `left` with column `col` in `right`. */
static float mat_row_col(mat4_t left, mat4_t right, size_t row, size_t col);

/* Row of m applied to a point, including translation. */
static float mat_row_point(mat4_t m, size_t row, vec3_t point);

/* Unit right = forward × up, with a fallback when the inputs are parallel. */
static vec3_t mat_unit_right(vec3_t forward, vec3_t up);

/* Rejects a missing or short normal buffer. Fails with MAT_ERR_ARG. */
static mat_status_t mat_validate_normal(const float *out_normal, size_t out_len);

/* Rejects a frustum that cannot form a projection. Fails with MAT_ERR_ARG. */
static mat_status_t mat_validate_frustum(mat_perspective_t frustum);

/* True when the linear part is orthonormal enough to invert as a rigid pose. */
static bool mat_is_rigid(mat4_t m);

/* True when the axis has length 1 within MAT_UNIT_EPS. */
static bool mat_axis_is_unit(vec3_t axis);

/* Test the local sphere against the clip planes used by the vertex shader. */
static bool mat_is_inside_planes(mat4_t clip, float radius, bool clamp_near);

/* True when the whole sphere lies outside one clip plane. */
static bool mat_is_outside_plane(mat4_t clip, size_t plane, float radius);

/* Returns one coefficient of the local plane formed by the W row plus a signed axis row. */
static float mat_plane_coefficient(mat4_t clip, size_t axis, float sign, size_t column);

/* Upper 3x3 of model. */
static mat_linear_t mat_linear(mat4_t model);

/* Determinant of a 3x3. */
static float mat_linear_det(mat_linear_t s);

/* Writes the inverse-transpose of s into out_normal. out_normal holds 9 floats. */
static void mat_write_normal(float *out_normal, mat_linear_t s, float det);

mat4_t mat_identity(void)
{
    mat4_t m = {{0.0f}};

    mat_put(&m, 0, 0, 1.0f);
    mat_put(&m, 1, 1, 1.0f);
    mat_put(&m, 2, 2, 1.0f);
    mat_put(&m, 3, 3, 1.0f);
    return m;
}

mat4_t mat_mul(mat4_t a, mat4_t b)
{
    mat4_t out = {{0.0f}};

    for (size_t col = 0; col < (size_t)MAT_ORDER; col++) {

        for (size_t row = 0; row < (size_t)MAT_ORDER; row++)
            mat_put(&out, row, col, mat_row_col(a, b, row, col));
    }
    return out;
}

mat4_t mat_translate(vec3_t position)
{
    return mat_replace_translation(mat_identity(), position);
}

mat4_t mat_replace_translation(mat4_t m, vec3_t position)
{
    mat_put_axis(&m, MAT_ORDER - 1, position);
    return m;
}

mat4_t mat_scale(vec3_t scale)
{
    mat4_t m = mat_identity();

    mat_put(&m, 0, 0, scale.x);
    mat_put(&m, 1, 1, scale.y);
    mat_put(&m, 2, 2, scale.z);
    return m;
}

mat4_t mat_rotate_x(float radians)
{
    float cosine = cosf(radians);
    float sine = sinf(radians);
    mat4_t m = mat_identity();

    mat_put(&m, 1, 1, cosine);
    mat_put(&m, 2, 1, sine);
    mat_put(&m, 1, 2, -sine);
    mat_put(&m, 2, 2, cosine);
    return m;
}

mat4_t mat_rotate_y(float radians)
{
    float cosine = cosf(radians);
    float sine = sinf(radians);
    mat4_t m = mat_identity();

    mat_put(&m, 0, 0, cosine);
    mat_put(&m, 2, 0, -sine);
    mat_put(&m, 0, 2, sine);
    mat_put(&m, 2, 2, cosine);
    return m;
}

mat4_t mat_rotate_z(float radians)
{
    float cosine = cosf(radians);
    float sine = sinf(radians);
    mat4_t m = mat_identity();

    mat_put(&m, 0, 0, cosine);
    mat_put(&m, 1, 0, sine);
    mat_put(&m, 0, 1, -sine);
    mat_put(&m, 1, 1, cosine);
    return m;
}

mat4_t mat_from_trs(vec3_t position, vec3_t euler_rad, vec3_t scale)
{
    mat4_t yaw = mat_rotate_y(euler_rad.y);
    mat4_t pitch = mat_rotate_x(euler_rad.x);
    mat4_t roll = mat_rotate_z(euler_rad.z);
    mat4_t rotation = mat_mul(yaw, mat_mul(pitch, roll));

    mat4_t translation = mat_translate(position);
    mat4_t sized = mat_scale(scale);
    return mat_mul(translation, mat_mul(rotation, sized));
}

mat_status_t mat_perspective(mat4_t *out, mat_perspective_t frustum)
{
    if (out == NULL)
        return MAT_ERR_ARG;
    MAT_TRY(mat_validate_frustum(frustum));

    float focal = 1.0f / tanf(frustum.fov_y_rad * 0.5f);
    float span = frustum.near_m - frustum.far_m;
    mat4_t projection = {{0.0f}};
    mat_put(&projection, 0, 0, focal / frustum.aspect);
    mat_put(&projection, 1, 1, focal);
    mat_put(&projection, 2, 2, (frustum.far_m + frustum.near_m) / span);
    mat_put(&projection, 3, 2, -1.0f);
    mat_put(&projection, 2, 3, (2.0f * frustum.far_m * frustum.near_m) / span);
    *out = projection;
    return MAT_OK;
}

mat_status_t mat_camera_world(mat4_t *out, vec3_t eye, vec3_t target, vec3_t up)
{
    if (out == NULL)
        return MAT_ERR_ARG;
    vec3_t forward = vec_normalize(vec_sub(target, eye));
    if (vec_length(forward) <= MAT_LENGTH_MIN)
        return MAT_ERR_DEGENERATE;

    vec3_t right = mat_unit_right(forward, up);
    vec3_t cam_up = vec_cross(right, forward);
    mat4_t world = mat_identity();
    mat_put_axis(&world, 0, right);
    mat_put_axis(&world, 1, cam_up);
    mat_put_axis(&world, 2, vec_scale(forward, -1.0f));
    mat_put_axis(&world, 3, eye);
    *out = world;
    return MAT_OK;
}

mat_status_t mat_rigid_inverse(mat4_t *out, mat4_t rigid)
{
    if (out == NULL)
        return MAT_ERR_ARG;
    if (!mat_is_rigid(rigid))
        return MAT_ERR_DEGENERATE;

    mat4_t inverse = mat_identity();
    for (size_t col = 0; col < (size_t)MAT_AXIS; col++) {

        for (size_t row = 0; row < (size_t)MAT_AXIS; row++)
            mat_put(&inverse, row, col, mat_elem(rigid, col, row));
    }
    vec3_t translation = mat_translation(rigid);
    vec3_t moved = vec_zero();
    moved.x = mat_elem(inverse, 0, 0) * translation.x
            + mat_elem(inverse, 0, 1) * translation.y
            + mat_elem(inverse, 0, 2) * translation.z;
    moved.y = mat_elem(inverse, 1, 0) * translation.x
            + mat_elem(inverse, 1, 1) * translation.y
            + mat_elem(inverse, 1, 2) * translation.z;
    moved.z = mat_elem(inverse, 2, 0) * translation.x
            + mat_elem(inverse, 2, 1) * translation.y
            + mat_elem(inverse, 2, 2) * translation.z;
    mat_put_axis(&inverse, 3, vec_scale(moved, -1.0f));
    *out = inverse;
    return MAT_OK;
}

vec3_t mat_mul_point(mat4_t m, vec3_t point)
{
    return vec_make(mat_row_point(m, 0, point),
                    mat_row_point(m, 1, point),
                    mat_row_point(m, 2, point));
}

vec3_t mat_mul_dir(mat4_t m, vec3_t direction)
{
    return vec_make(mat_elem(m, 0, 0) * direction.x + mat_elem(m, 0, 1) * direction.y
                        + mat_elem(m, 0, 2) * direction.z,
                    mat_elem(m, 1, 0) * direction.x + mat_elem(m, 1, 1) * direction.y
                        + mat_elem(m, 1, 2) * direction.z,
                    mat_elem(m, 2, 0) * direction.x + mat_elem(m, 2, 1) * direction.y
                        + mat_elem(m, 2, 2) * direction.z);
}

vec3_t mat_forward(mat4_t m)
{
    return mat_mul_dir(m, vec_make(0.0f, 0.0f, -1.0f));
}

vec3_t mat_right(mat4_t m)
{
    return vec_make(mat_elem(m, 0, 0), mat_elem(m, 1, 0), mat_elem(m, 2, 0));
}

vec3_t mat_up_axis(mat4_t m)
{
    return vec_make(mat_elem(m, 0, 1), mat_elem(m, 1, 1), mat_elem(m, 2, 1));
}

vec3_t mat_translation(mat4_t m)
{
    return vec_make(mat_elem(m, 0, 3), mat_elem(m, 1, 3), mat_elem(m, 2, 3));
}

bool mat_is_sphere_visible(mat4_t clip, float radius)
{
    return mat_is_inside_planes(clip, radius, false);
}

bool mat_is_sphere_visible_near_clamped(mat4_t clip, float radius)
{
    return mat_is_inside_planes(clip, radius, true);
}

bool mat_is_sphere_visible_at(mat4_t clip, vec3_t centre, float radius)
{
    /* Translating a sphere changes only the last column, including the perspective W. */
    for (size_t row = 0; row < MAT_ORDER; row++) {
        float offset = mat_row_point(clip, row, centre);
        mat_put(&clip, row, MAT_CLIP_W, offset);
    }
    return mat_is_sphere_visible(clip, radius);
}

mat_status_t mat_normal(float *out_normal, size_t out_len, mat4_t model)
{
    MAT_TRY(mat_validate_normal(out_normal, out_len));
    mat_linear_t linear = mat_linear(model);
    float det = mat_linear_det(linear);
    if (!isfinite(det) || fabsf(det) < MAT_DET_MIN)
        return MAT_ERR_DEGENERATE;
    mat_write_normal(out_normal, linear, det);
    return MAT_OK;
}

static bool mat_is_inside_planes(mat4_t clip, float radius, bool clamp_near)
{
    for (size_t plane = 0; plane < MAT_AXIS * MAT_PLANE_SIDES; plane++) {
        if (clamp_near && plane == MAT_NEAR_PLANE)
            continue;
        if (mat_is_outside_plane(clip, plane, radius))
            return false;
    }
    return true;
}

static bool mat_is_outside_plane(mat4_t clip, size_t plane, float radius)
{
    assert(plane < MAT_AXIS * MAT_PLANE_SIDES);
    size_t axis = plane / MAT_PLANE_SIDES;
    float sign = MAT_PLANE_SIGNS[plane % MAT_PLANE_SIDES];
    float offset = mat_plane_coefficient(clip, axis, sign, MAT_CLIP_W);
    /* A plane containing the centre cannot exclude a sphere of nonnegative radius. */
    if (offset >= 0 && radius >= 0)
        return false;
    vec3_t normal = vec_make(mat_plane_coefficient(clip, axis, sign, 0),
                             mat_plane_coefficient(clip, axis, sign, 1),
                             mat_plane_coefficient(clip, axis, sign, MAT_CLIP_Z));
    return offset < -radius * vec_length(normal);
}

static float mat_plane_coefficient(mat4_t clip, size_t axis, float sign, size_t column)
{
    assert(axis < MAT_AXIS && column < MAT_ORDER);
    assert(sign == 1 || sign == -1);
    return mat_elem(clip, MAT_CLIP_W, column) + sign * mat_elem(clip, axis, column);
}

static void mat_put(mat4_t *m, size_t row, size_t col, float value)
{
    assert(m != NULL);
    assert(row < (size_t)MAT_ORDER);
    assert(col < (size_t)MAT_ORDER);
    m->m[col * (size_t)MAT_ORDER + row] = value;
}

static float mat_row_col(mat4_t left, mat4_t right, size_t row, size_t col)
{
    assert(row < (size_t)MAT_ORDER);
    assert(col < (size_t)MAT_ORDER);
    float sum = 0.0f;
    for (size_t k = 0; k < (size_t)MAT_ORDER; k++)
        sum += mat_elem(left, row, k) * mat_elem(right, k, col);
    return sum;
}

static void mat_put_axis(mat4_t *m, size_t col, vec3_t axis)
{
    assert(m != NULL);
    assert(col < (size_t)MAT_ORDER);
    mat_put(m, 0, col, axis.x);
    mat_put(m, 1, col, axis.y);
    mat_put(m, 2, col, axis.z);
}

static mat_status_t mat_validate_frustum(mat_perspective_t frustum)
{
    if (frustum.aspect <= 0.0f)
        return MAT_ERR_ARG;
    if (frustum.near_m <= 0.0f)
        return MAT_ERR_ARG;
    if (frustum.far_m <= frustum.near_m)
        return MAT_ERR_ARG;
    if (frustum.fov_y_rad <= 0.0f)
        return MAT_ERR_ARG;
    return MAT_OK;
}

static vec3_t mat_unit_right(vec3_t forward, vec3_t up)
{
    vec3_t right = vec_cross(forward, up);

    if (vec_length(right) > MAT_LENGTH_MIN)
        return vec_normalize(right);
    right = vec_cross(forward, vec_make(1.0f, 0.0f, 0.0f));
    if (vec_length(right) > MAT_LENGTH_MIN)
        return vec_normalize(right);
    return vec_make(0.0f, 0.0f, 1.0f);
}

static bool mat_is_rigid(mat4_t m)
{
    if (!mat_axis_is_unit(mat_right(m)))
        return false;
    if (!mat_axis_is_unit(mat_up_axis(m)))
        return false;
    if (!mat_axis_is_unit(mat_forward(m)))
        return false;
    if (fabsf(vec_dot(mat_right(m), mat_up_axis(m))) > MAT_UNIT_EPS)
        return false;
    return true;
}

static float mat_elem(mat4_t m, size_t row, size_t col)
{
    assert(row < (size_t)MAT_ORDER);
    assert(col < (size_t)MAT_ORDER);
    return m.m[col * (size_t)MAT_ORDER + row];
}

static float mat_row_point(mat4_t m, size_t row, vec3_t point)
{
    assert(row < (size_t)MAT_ORDER);
    return mat_elem(m, row, 0) * point.x
         + mat_elem(m, row, 1) * point.y
         + mat_elem(m, row, 2) * point.z
         + mat_elem(m, row, 3);
}

static mat_status_t mat_validate_normal(const float *out_normal, size_t out_len)
{
    if (out_normal == NULL)
        return MAT_ERR_ARG;
    if (out_len < (size_t)MAT_NORMAL_FLOATS)
        return MAT_ERR_ARG;
    return MAT_OK;
}

static mat_linear_t mat_linear(mat4_t model)
{
    return (mat_linear_t){
        .a00 = mat_elem(model, 0, 0),
        .a01 = mat_elem(model, 0, 1),
        .a02 = mat_elem(model, 0, 2),
        .a10 = mat_elem(model, 1, 0),
        .a11 = mat_elem(model, 1, 1),
        .a12 = mat_elem(model, 1, 2),
        .a20 = mat_elem(model, 2, 0),
        .a21 = mat_elem(model, 2, 1),
        .a22 = mat_elem(model, 2, 2),
    };
}

static float mat_linear_det(mat_linear_t s)
{
    return s.a00 * (s.a11 * s.a22 - s.a12 * s.a21)
         - s.a01 * (s.a10 * s.a22 - s.a12 * s.a20)
         + s.a02 * (s.a10 * s.a21 - s.a11 * s.a20);
}

static void mat_write_normal(float *out_normal, mat_linear_t s, float det)
{
    assert(out_normal != NULL);
    assert(fabsf(det) >= MAT_DET_MIN);
    /* Store the cofactor matrix by column. Its transpose would give the inverse. */
    out_normal[0] = (s.a11 * s.a22 - s.a12 * s.a21) / det;
    out_normal[1] = (s.a02 * s.a21 - s.a01 * s.a22) / det;
    out_normal[2] = (s.a01 * s.a12 - s.a02 * s.a11) / det;
    out_normal[3] = (s.a12 * s.a20 - s.a10 * s.a22) / det;
    out_normal[4] = (s.a00 * s.a22 - s.a02 * s.a20) / det;
    out_normal[5] = (s.a02 * s.a10 - s.a00 * s.a12) / det;
    out_normal[6] = (s.a10 * s.a21 - s.a11 * s.a20) / det;
    out_normal[7] = (s.a01 * s.a20 - s.a00 * s.a21) / det;
    out_normal[8] = (s.a00 * s.a11 - s.a01 * s.a10) / det;
}

static bool mat_axis_is_unit(vec3_t axis)
{
    return fabsf(vec_length(axis) - 1.0f) < MAT_UNIT_EPS;
}
