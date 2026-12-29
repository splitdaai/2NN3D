#ifndef NN_MAT_H
#define NN_MAT_H

#include <stddef.h>

#include "nn3d/vec.h"

enum {
    MAT_ORDER = 4,
    MAT_FLOATS = MAT_ORDER * MAT_ORDER,
    MAT_NORMAL_FLOATS = 9
};

/* Upper limit of a perspective field of view in radians. */
extern const float MAT_PI;

typedef enum {
    MAT_OK = 0,
    MAT_ERR_ARG = -1,
    MAT_ERR_DEGENERATE = -2
} mat_status_t;

/* Column-major 4x4. Element (row, col) lives at col * MAT_ORDER + row. */
typedef struct {
    float m[MAT_FLOATS];
} mat4_t;

typedef struct {
    float fov_y_rad;
    float aspect;
    float near_m;
    float far_m;
} mat_perspective_t;

/* Identity matrix. */
mat4_t mat_identity(void);

/* Product a * b. Column vectors are multiplied on the right. */
mat4_t mat_mul(mat4_t a, mat4_t b);

/* Translation matrix. */
mat4_t mat_translate(vec3_t position);

/* Returns a copy with only the xyz entries of the translation column replaced. */
mat4_t mat_replace_translation(mat4_t m, vec3_t position);

/* Axis scale matrix. */
mat4_t mat_scale(vec3_t scale);

/* Rotation about +X, in radians. */
mat4_t mat_rotate_x(float radians);

/* Rotation about +Y, in radians. Positive yaw turns counter-clockwise from above. */
mat4_t mat_rotate_y(float radians);

/* Rotation about +Z, in radians. */
mat4_t mat_rotate_z(float radians);

/* Local matrix T * Ry * Rx * Rz * S. Euler is (pitch, yaw, roll). */
mat4_t mat_from_trs(vec3_t position, vec3_t euler_rad, vec3_t scale);

/* Perspective projection. Fails with MAT_ERR_ARG when the frustum is unusable. */
mat_status_t mat_perspective(mat4_t *out, mat_perspective_t frustum);

/* Rigid camera world matrix. Local -Z points from eye toward target.
 * Check: eye (0,0,6), target origin, up +Y => forward (0,0,-1), right (1,0,0).
 * Fails with MAT_ERR_ARG on a NULL output. Fails with MAT_ERR_DEGENERATE when
 * eye and target coincide. */
mat_status_t mat_camera_world(mat4_t *out, vec3_t eye, vec3_t target, vec3_t up);

/* Inverse of a rigid matrix. Fails with MAT_ERR_ARG on a NULL output.
 * Fails with MAT_ERR_DEGENERATE when the linear part is not orthonormal. */
mat_status_t mat_rigid_inverse(mat4_t *out, mat4_t rigid);

/* Transforms a point (w = 1). */
vec3_t mat_mul_point(mat4_t m, vec3_t point);

/* Transforms a direction (w = 0). */
vec3_t mat_mul_dir(mat4_t m, vec3_t direction);

/* Local -Z axis of m, in the parent frame. This is the engine forward. */
vec3_t mat_forward(mat4_t m);

/* Local +X axis of m. */
vec3_t mat_right(mat4_t m);

/* Local +Y axis of m. */
vec3_t mat_up_axis(mat4_t m);

/* Translation column of m. */
vec3_t mat_translation(mat4_t m);

/* True if the local origin-centred sphere may intersect the clip volume.
 * clip transforms local coordinates directly to homogeneous clip coordinates. */
bool mat_is_sphere_visible(mat4_t clip, float radius);

/* As above, for a shader that clamps vertices at the near plane.
 * The four sides and the far plane still reject a sphere entirely outside them. */
bool mat_is_sphere_visible_near_clamped(mat4_t clip, float radius);

/* Test a sphere in the input space of clip. Reuse one view-projection for many centres. */
bool mat_is_sphere_visible_at(mat4_t clip, vec3_t centre, float radius);

/* Inverse-transpose of the upper 3x3, column-major, MAT_NORMAL_FLOATS floats.
 * Fails with MAT_ERR_ARG on a NULL or short buffer. Fails with
 * MAT_ERR_DEGENERATE for a non-finite or nearly zero determinant. */
mat_status_t mat_normal(float *out_normal, size_t out_len, mat4_t model);

#endif /* NN_MAT_H */
