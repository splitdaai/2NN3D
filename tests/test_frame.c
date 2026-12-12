/* test_frame.c: pins the coordinate frame: -Z forward, +Y up, CCW yaw. */

#include <math.h>

#include "nn3d/camera.h"
#include "nn3d/control.h"
#include "nn3d/path.h"
#include "test.h"

static const float FRAME_QUARTER_TURN_RAD = 1.57079632f;
static const float FRAME_NEAR_M = 0.1f;
static const float FRAME_FAR_M = 100.0f;
static const float FRAME_EYE_Z = 6.0f;
static const float FRAME_BOOM_DISTANCE_M = 6.5f;
static const float FRAME_BOOM_HEIGHT_M = 1.8f;

/* Checks the inclusive component bounds used by the frame comparisons. */
static void test_frame_vector_tolerance(void);

/* Yaw, the right-hand cross product, and the euler round trip. */
static void test_frame_axes(void);

/* Wish directions and the chase boom offset. */
static void test_frame_motion(void);

/* View and projection of points on the camera axis. */
static void test_frame_view(void);

/* path_join separators and limits. */
static void test_frame_paths(void);

/* Tests the clip planes against inside, outside and crossing spheres. */
static void test_frame_culling(void);

void test_frame_run(void)
{
    test_frame_vector_tolerance();
    test_frame_axes();
    test_frame_motion();
    test_frame_view();
    test_frame_paths();
    test_frame_culling();
}

static void test_frame_vector_tolerance(void)
{
    vec3_t zero = vec_zero();
    vec3_t edge = vec_make(-1, 1, -1);
    vec3_t infinite = vec_make(INFINITY, 0, 0);

    test_check(vec_near(edge, zero, 1), "each component may equal the tolerance");
    test_check(!vec_near(zero, vec_up(), 0), "zero tolerance rejects a difference");
    test_check(!vec_near(vec_make(NAN, 0, 0), zero, 1), "reject NaN in x");
    test_check(!vec_near(zero, vec_make(0, NAN, 0), 1), "reject NaN in y");
    test_check(!vec_near(vec_make(0, 0, NAN), zero, 1), "reject NaN in z");
    test_check(!vec_near(infinite, infinite, 1), "reject an undefined difference");
    test_check(!vec_near(zero, zero, NAN), "reject NaN tolerance");
}

static void test_frame_axes(void)
{
    vec3_t unit = vec_make(1.0f, 1.0f, 1.0f);
    vec3_t forward = vec_make(0.0f, 0.0f, -1.0f);
    vec3_t left = vec_make(-1.0f, 0.0f, 0.0f);
    mat4_t rest = mat_from_trs(vec_zero(), vec_zero(), unit);
    mat4_t yawed = mat_from_trs(vec_zero(), vec_make(0.0f, FRAME_QUARTER_TURN_RAD, 0.0f), unit);
    mat4_t round_trip = mat_from_trs(vec_zero(), camera_euler_from_forward(left), unit);

    test_check(test_near_vec(mat_forward(rest), forward), "yaw 0 looks along -Z");
    test_check(test_near_vec(vec_cross(forward, vec_up()), vec_make(1.0f, 0.0f, 0.0f)),
               "forward cross up is right");
    test_check(test_near_vec(mat_forward(yawed), left), "positive yaw turns left");
    test_check(test_near_vec(mat_forward(round_trip), left), "euler round trip");
}

static void test_frame_motion(void)
{
    vec3_t forward = vec_make(0.0f, 0.0f, -1.0f);
    vec3_t right = vec_make(1.0f, 0.0f, 0.0f);
    vec3_t boom = camera_boom(0.0f, FRAME_BOOM_DISTANCE_M, FRAME_BOOM_HEIGHT_M);
    vec3_t diagonal = control_wish_dir(forward, 1.0f, 1.0f);

    test_check(test_near_vec(control_wish_dir(forward, 1.0f, 0.0f), forward), "wish forward");
    test_check(test_near_vec(control_wish_dir(forward, 0.0f, 1.0f), right), "wish strafe");
    test_check(test_near(vec_length(diagonal), 1.0f), "diagonal wish is unit length");
    test_check(test_near_vec(control_fly_dir(forward, 0.0f, 0.0f, 1.0f), vec_up()),
               "fly rise is world up");
    test_check(test_near_vec(boom, vec_make(0.0f, FRAME_BOOM_HEIGHT_M, FRAME_BOOM_DISTANCE_M)),
               "boom sits behind");
}

static void test_frame_view(void)
{
    mat4_t world = mat_identity();
    mat4_t view = mat_identity();
    mat4_t projection = mat_identity();
    mat_perspective_t frustum = {
        .fov_y_rad = 1.0f, .aspect = 1.0f, .near_m = FRAME_NEAR_M, .far_m = FRAME_FAR_M
    };
    vec3_t eye = vec_make(0.0f, 0.0f, FRAME_EYE_Z);

    test_check(mat_camera_world(&world, eye, vec_zero(), vec_up()) == MAT_OK, "camera world");
    test_check(mat_rigid_inverse(&view, world) == MAT_OK, "camera inverse");
    test_check(test_near_vec(mat_mul_point(view, vec_zero()), vec_make(0.0f, 0.0f, -FRAME_EYE_Z)),
               "origin is in front of the eye");
    test_check(mat_perspective(&projection, frustum) == MAT_OK, "perspective");

    vec3_t clip = mat_mul_point(projection, vec_make(0.0f, 0.0f, -FRAME_NEAR_M));
    test_check(test_near(clip.z / FRAME_NEAR_M, -1.0f), "near plane maps to ndc -1");
    frustum.aspect = 0.0f;
    test_check(mat_perspective(&projection, frustum) != MAT_OK, "zero aspect is rejected");
}

static void test_frame_paths(void)
{
    char buf[PATH_BYTES];
    char tiny[2];

    test_check(path_join(buf, sizeof(buf), "root", "a.txt") == PATH_OK, "join adds separator");
    test_check(buf[4] == '/' && buf[5] == 'a', "separator placed");
    test_check(path_join(buf, sizeof(buf), "root/", "a.txt") == PATH_OK, "join keeps separator");
    test_check(buf[5] == 'a', "separator not doubled");
    test_check(path_join(buf, sizeof(buf), "", "a.txt") == PATH_OK && buf[0] == 'a',
               "empty root yields tail");
    test_check(path_join(tiny, sizeof(tiny), "root", "a.txt") == PATH_ERR_LIMIT, "join limit");
    test_check(path_join(NULL, sizeof(buf), "root", "a.txt") == PATH_ERR_ARG, "join null");
}

static void test_frame_culling(void)
{
    mat4_t clip = mat_identity();
    test_check(mat_is_sphere_visible(clip, 0.5f), "inside clip volume");
    const vec3_t outside[] = {{2,0,0}, {-2,0,0}, {0,2,0}, {0,-2,0}, {0,0,2}, {0,0,-2}};
    for (size_t idx = 0; idx < sizeof(outside) / sizeof(outside[0]); idx++) {
        clip = mat_translate(outside[idx]);
        test_check(!mat_is_sphere_visible(clip, 0.5f), "sphere beyond clip plane");
        test_check(mat_is_sphere_visible(clip, 1.0f), "tangent sphere touches clip plane");
        test_check(mat_is_sphere_visible(clip, 1.5f), "sphere straddles clip plane");
        clip = mat_translate(vec_scale(outside[idx], 0.5f));
        test_check(mat_is_sphere_visible(clip, 0.0f), "point on clip plane");
    }
    clip = mat_translate(vec_make(1, 0, 2));
    test_check(!mat_is_sphere_visible(clip, 0.5f), "a later plane still rejects the sphere");
    mat4_t projection = {0};
    mat_perspective_t lens = {.fov_y_rad = 1, .aspect = 1, .near_m = 0.1f, .far_m = 10};
    mat_status_t status = mat_perspective(&projection, lens);
    if (!test_check(status == MAT_OK, "perspective for culling"))
        return;
    clip = mat_mul(projection, mat_translate(vec_make(0, 0, -3)));
    test_check(mat_is_sphere_visible(clip, 0.5f), "sphere in front of camera");
    clip = mat_mul(projection, mat_translate(vec_make(0, 0, 3)));
    test_check(!mat_is_sphere_visible(clip, 0.5f), "sphere behind camera");
    clip = mat_mul(mat_translate(vec_make(2, 0, 0)), mat_scale(vec_make(3, 1, 1)));
    test_check(mat_is_sphere_visible(clip, 0.5f), "nonuniform scale reaches the frustum");
}
