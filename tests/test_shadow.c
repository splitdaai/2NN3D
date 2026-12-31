/* test_shadow.c: checks the light-space volume without a graphics context. */

#include <assert.h>
#include <fenv.h>
#include <float.h>
#include <math.h>

#include "nn3d/camera.h"
#include "nn3d/shadow.h"
#include "../src/gfx/render_shadow.h"
#include "test.h"

enum {
    TEST_SHADOW_STEPS = 32,
    TEST_SHADOW_NEAR = 1,
    TEST_SHADOW_RIGHT = 2,
    TEST_SHADOW_TOP = 4,
    TEST_SHADOW_CORNERS = 8
};
static const float TEST_SHADOW_HALF = 0.5f;
static const float TEST_SHADOW_MOVE = 0.8f;
static const float TEST_SHADOW_PITCH = 0.1f;
static const float TEST_SHADOW_ROLL = -0.5f;
static const float TEST_SHADOW_FOV_GAIN_RAD = 0.4f;
static const float TEST_SHADOW_TEXEL_EPS = 0.001f;
static const float TEST_SHADOW_BOUND_EPS = 0.00001f;
static const double TEST_SHADOW_SPLIT_EPS = 1e-6;
static const vec3_t TEST_SHADOW_EYE = {.x = -200, .y = 40, .z = 300};
static const shadow_cfg_t TEST_SHADOW_LONG_RANGE = {
    .cascades = SHADOW_MAX_CASCADES, .distance_m = 100000, .split_blend = 1
};
static const mat_perspective_t TEST_SHADOW_LONG_LENS = {
    .near_m = 0.1f, .aspect = 1, .fov_y_rad = 1
};
static const shadow_cfg_t TEST_SHADOW_CASCADES = {
    .cascades = SHADOW_MAX_CASCADES, .distance_m = 150, .split_blend = 0.65f,
    .size_px = SHADOW_DEFAULT_SIZE
};
static const mat_perspective_t TEST_SHADOW_LENS = {
    .near_m = 0.1f, .far_m = 500, .aspect = 1.8f, .fov_y_rad = 1.2f
};
static const mat_perspective_t TEST_SHADOW_NARROW = {
    .near_m = 0.1f, .far_m = 500, .aspect = 1, .fov_y_rad = 0.2f
};
static const vec3_t TEST_SHADOW_SUN = {.x = 1, .y = -4, .z = 1};

/* Project all near and far corners into the fitted light volume. */
static void test_shadow_corners(const shadow_slice_t *slice, shadow_camera_t camera);

/* Calculate one blended split directly, independent of the geometric progression. */
static double test_shadow_expected(shadow_cfg_t cfg, float near_m, size_t edge);

/* Check the intervals for one view and a given number of cascades. */
static void test_shadow_range(shadow_cfg_t cfg, shadow_camera_t camera);

/* A turn leaves extents fixed and a sub-texel move crosses at most one grid cell. */
static void test_shadow_grid(void);

/* Frustum corners must follow the current speed-dependent perspective. */
static void test_shadow_motion(void);

/* Verify one displacement in units of the original cascade's texel. */
static void test_shadow_move(const shadow_slice_t *slice, size_t index);

/* A snapped coordinate stays put or advances one texel in either direction. */
static bool test_shadow_is_step(float texels);

/* Check the tight bounding sphere against actual corners, including the guard band. */
static void test_shadow_sphere(mat_perspective_t lens, bool narrow);

/* Return the distance from an on-axis centre to a corner at the given depth. */
static float test_shadow_corner_distance(mat_perspective_t lens, float center_m, float depth_m);

/* A caster two metres above the ground must survive the smallest logarithmic tile. */
static void test_shadow_extension(void);

/* Check public configuration limits independently of fitting a camera. */
static void test_shadow_limits(void);

/* Reject an invalid pose or partition. */
static void test_shadow_invalid_fit(void);

/* Exercise the perspective limits of the shadow camera. */
static void test_shadow_invalid_lens(void);

/* Verify that the named invalid input leaves the output untouched. */
static void test_shadow_reject(const char *name, shadow_cfg_t cfg, shadow_camera_t camera);

/* Check small logarithmic splits when the uniform interval is much larger. */
static void test_shadow_long_range(void);

/* Original fixed-cube behaviour and validation remain available. */
static void test_shadow_fixed(void);

/* Exercise exact depth inputs and visibility without a device or heap allocation. */
static void test_shadow_history(void);

/* A moving caster invalidates both the tile it left and the newly touched tile. */
static void test_shadow_tiles(renderer_t *renderer, render_pass_t *pass);

/* Check accumulated subregions under motion, removal and projection changes. */
static void test_shadow_regions(renderer_t *renderer, render_pass_t *pass);

/* Changing sort order must not invalidate stationary casters in other slots. */
static void test_shadow_slots(renderer_t *renderer, render_pass_t *pass);

/* Cover skewed transforms, tile clipping and invalid projected bounds. */
static void test_shadow_bounds(void);

void test_shadow_run(void)
{
    shadow_cfg_t cascades = TEST_SHADOW_CASCADES;
    for (uint32_t count = SHADOW_MIN_CASCADES; count <= SHADOW_MAX_CASCADES; ++count) {
        cascades.cascades = count;
        for (size_t i = 0; i <= TEST_SHADOW_STEPS; ++i) {
            cascades.split_blend = (float)i / (float)TEST_SHADOW_STEPS;
            vec3_t rotation = vec_make(TEST_SHADOW_PITCH * (float)i, (float)i,
                                       TEST_SHADOW_ROLL);
            mat4_t world = mat_from_trs(TEST_SHADOW_EYE, rotation, vec_make(1, 1, 1));
            shadow_camera_t camera = {.lens = TEST_SHADOW_LENS, .world = world};
            test_shadow_range(cascades, camera);
        }
    }
    test_shadow_grid();
    test_shadow_motion();
    test_shadow_sphere(TEST_SHADOW_LENS, false);
    test_shadow_sphere(TEST_SHADOW_NARROW, true);
    test_shadow_extension();
    test_shadow_limits();
    test_shadow_invalid_fit();
    test_shadow_invalid_lens();
    test_shadow_long_range();
    test_shadow_fixed();
    test_shadow_history();
}

static void test_shadow_corners(const shadow_slice_t *slice, shadow_camera_t camera)
{
    assert(slice != NULL);
    for (uint32_t k = 0; k < TEST_SHADOW_CORNERS; ++k) {
        float depth = k & TEST_SHADOW_NEAR ? slice->near_m : slice->far_m;
        float y = depth * tanf(camera.lens.fov_y_rad * TEST_SHADOW_HALF);
        float x = camera.lens.aspect * y;
        vec3_t local = vec_make(k & TEST_SHADOW_RIGHT ? x : -x,
                                k & TEST_SHADOW_TOP ? y : -y, -depth);
        vec3_t clip = mat_mul_point(slice->clip, mat_mul_point(camera.world, local));
        test_check(fabsf(clip.x) <= 1 && fabsf(clip.y) <= 1 && fabsf(clip.z) <= 1,
                   "frustum corner inside cascade");
    }
}

static void test_shadow_range(shadow_cfg_t cfg, shadow_camera_t camera)
{
    shadow_fit_t fit = {0};
    shadow_status_t status = shadow_fit(&fit, cfg, TEST_SHADOW_SUN, camera);
    if (!test_check(status == SHADOW_OK, "turning view"))
        return;
    float previous = camera.lens.near_m;
    for (size_t i = 0; i < cfg.cascades; ++i) {
        const shadow_slice_t *slice = &fit.slices[i];
        test_check(slice->near_m == previous && slice->far_m > previous, "ordered splits");
        double expected = test_shadow_expected(cfg, camera.lens.near_m, i + 1);
        test_check(fabs(slice->far_m / expected - 1) < TEST_SHADOW_SPLIT_EPS,
                   "uniform to logarithmic blend");
        test_shadow_corners(slice, camera);
        previous = slice->far_m;
    }
    test_check(previous == cfg.distance_m, "exact far coverage");
}

static double test_shadow_expected(shadow_cfg_t cfg, float near_m, size_t edge)
{
    assert(edge > 0 && edge <= cfg.cascades && near_m > 0);
    double fraction = (double)edge / cfg.cascades;
    double linear = near_m + fraction * ((double)cfg.distance_m - near_m);
    double log_end = near_m * pow((double)cfg.distance_m / near_m, fraction);
    return linear + cfg.split_blend * (log_end - linear);
}

static void test_shadow_grid(void)
{
    shadow_camera_t camera = { .lens = TEST_SHADOW_LENS, .world = mat_identity() };
    shadow_fit_t original = {0};
    shadow_fit_t rotated = {0};
    shadow_cfg_t cfg = TEST_SHADOW_CASCADES;
    shadow_status_t status = shadow_fit(&original, cfg, TEST_SHADOW_SUN, camera);
    if (!test_check(status == SHADOW_OK, "fit range"))
        return;
    camera.world = mat_rotate_y(1);
    status = shadow_fit(&rotated, cfg, TEST_SHADOW_SUN, camera);
    if (!test_check(status == SHADOW_OK, "yaw"))
        return;
    for (size_t i = 0; i < TEST_SHADOW_CASCADES.cascades; ++i) {
        const shadow_slice_t *slice = &original.slices[i];
        test_check(rotated.slices[i].radius_m == slice->radius_m, "fixed extent under rotation");
        test_shadow_move(slice, i);
    }
}

static void test_shadow_motion(void)
{
    camera_cfg_t cfg = {
        .lens = {.fov_y_rad = 1, .near_m = 0.1f, .far_m = 500},
        .motion = {.motion_scale = TEST_SHADOW_HALF, .speed_fov_rad = TEST_SHADOW_FOV_GAIN_RAD},
        .chase = {.min_length_m = 1, .terrain_samples = 1}
    };
    camera_t camera = {0};
    camera_status_t status = camera_init(&camera, cfg);
    if (!test_check(status == CAMERA_OK, "fitted camera"))
        return;
    camera.motion.fov_rad = cfg.motion.speed_fov_rad;
    shadow_camera_t view = {.world = mat_identity()};
    float aspect = TEST_SHADOW_LENS.aspect;
    status = camera_frustum(&camera, &view.lens, aspect);
    if (!test_check(status == CAMERA_OK, "sample moving camera"))
        return;
    mat4_t projection = {0};
    status = camera_projection(&camera, &projection, aspect);
    float height = tanf(TEST_SHADOW_HALF * view.lens.fov_y_rad);
    test_check(status == CAMERA_OK && test_near(mat_up_axis(projection).y * height, 1) &&
               test_near(mat_right(projection).x * height * aspect, 1) &&
               view.lens.fov_y_rad > cfg.lens.fov_y_rad, "fitted lens matches projection");
    test_shadow_range(TEST_SHADOW_CASCADES, view);
    status = camera_frustum(&camera, &view.lens, NAN);
    test_check(status == CAMERA_ERR_ARG, "reject nonfinite camera aspect");
}

static void test_shadow_move(const shadow_slice_t *slice, size_t index)
{
    assert(slice != NULL && index < TEST_SHADOW_CASCADES.cascades);
    shadow_fit_t moved = {0};
    shadow_camera_t camera = {
        .lens = TEST_SHADOW_LENS,
        .world = mat_translate(vec_make(slice->texel_m * TEST_SHADOW_MOVE, 0, 0))
    };
    shadow_status_t status = shadow_fit(&moved, TEST_SHADOW_CASCADES, TEST_SHADOW_SUN, camera);
    if (!test_check(status == SHADOW_OK, "grid move"))
        return;
    vec3_t p = mat_mul_point(moved.slices[index].clip, slice->center);
    float x = p.x * TEST_SHADOW_HALF * (float)TEST_SHADOW_CASCADES.size_px;
    float y = p.y * TEST_SHADOW_HALF * (float)TEST_SHADOW_CASCADES.size_px;
    test_check(test_shadow_is_step(x) && test_shadow_is_step(y), "whole shadow texel shift");
}

static bool test_shadow_is_step(float texels)
{
    float closest = roundf(texels);
    return fabsf(closest) <= 1 && fabsf(closest - texels) < TEST_SHADOW_TEXEL_EPS;
}

static void test_shadow_sphere(mat_perspective_t lens, bool narrow)
{
    shadow_camera_t camera = {.lens = lens, .world = mat_identity()};
    shadow_cfg_t cfg = TEST_SHADOW_CASCADES;
    cfg.size_px = 0;
    shadow_fit_t fit = {0};
    /* Align light and camera to keep snapping off the depth axis. */
    shadow_status_t status = shadow_fit(&fit, cfg, vec_make(0, 0, -1), camera);
    if (!test_check(status == SHADOW_OK, "axis-aligned fit"))
        return;
    const shadow_slice_t *slice = fit.slices;
    test_shadow_corners(slice, camera);
    float depth = slice->radius_m - slice->center.z;
    float near_m = test_shadow_corner_distance(lens, depth, slice->near_m);
    float far_m = test_shadow_corner_distance(lens, depth, slice->far_m);
    if (narrow) {
        test_check(depth < slice->far_m && fabsf(far_m - near_m) < TEST_SHADOW_BOUND_EPS,
                   "narrow sphere touches both corner rings");
    } else {
        test_check(fabsf(depth - slice->far_m) < TEST_SHADOW_BOUND_EPS,
                   "wide sphere centred on far plane");
    }
    float pixels = (float)SHADOW_DEFAULT_SIZE;
    float expected = fmaxf(near_m, far_m) * pixels / (pixels - 2);
    test_check(fabsf(slice->radius_m / expected - 1) < TEST_SHADOW_BOUND_EPS,
               "farthest corner plus one guard texel per side");
    test_check(fabsf(slice->texel_m * pixels / slice->radius_m - 2) < TEST_SHADOW_BOUND_EPS,
               "zero tile size uses default resolution");
}

static float test_shadow_corner_distance(mat_perspective_t lens, float center_m, float depth_m)
{
    float y = depth_m * tanf(lens.fov_y_rad * TEST_SHADOW_HALF);
    return vec_length(vec_make(y * lens.aspect, y, depth_m - center_m));
}

static void test_shadow_extension(void)
{
    shadow_cfg_t cfg = {.cascades = 4, .distance_m = 100, .split_blend = 1};
    shadow_camera_t camera = {.lens = TEST_SHADOW_LENS, .world = mat_identity()};
    camera.lens.aspect = 1;
    shadow_fit_t fit = {0};
    shadow_status_t status = shadow_fit(&fit, cfg, vec_make(0, -1, 0), camera);
    if (!test_check(status == SHADOW_OK, "smallest logarithmic tile"))
        return;
    mat4_t light = fit.slices[0].clip;
    vec3_t ground = mat_mul_point(light, vec_make(0, 0, -0.5f));
    test_check(test_near(ground.z, 0.5f), "ground occupies far half of receiver volume");
    mat4_t caster = mat_mul(light, mat_translate(vec_make(0, 2, -0.5f)));
    test_check(!mat_is_sphere_visible(caster, 0), "two metres up-light exceeds receiver depth");
    test_check(mat_is_sphere_visible_near_clamped(caster, 0), "caster reaches first tile");
}

static void test_shadow_limits(void)
{
    shadow_cfg_t cfg = TEST_SHADOW_CASCADES;
    cfg.size_px = 0;
    test_check(shadow_tile_size(cfg) == 1024, "default shadow map width");
    cfg.size_px = 4;
    test_check(shadow_tile_size(cfg) == 4 && shadow_is_valid(cfg, TEST_SHADOW_SUN),
               "smallest supported tile");
    cfg.size_px = 3;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "insufficient guard margin");
    cfg = TEST_SHADOW_CASCADES;
    cfg.cascades = SHADOW_MAX_CASCADES + 1;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "cascade array capacity");
    cfg = TEST_SHADOW_CASCADES;
    cfg.distance_m = 0;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "zero shadow distance");
    cfg.distance_m = -1;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "negative shadow distance");
    cfg.distance_m = INFINITY;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "unbounded shadow distance");
    cfg = TEST_SHADOW_CASCADES;
    cfg.split_blend = -1;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "negative blend");
    cfg.split_blend = 2;
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "blend above one");
    cfg = TEST_SHADOW_CASCADES;
    cfg.radius_m = 1;
    mat4_t clip = mat_identity();
    shadow_status_t status = shadow_projection(&clip, cfg, TEST_SHADOW_SUN);
    test_check(status == SHADOW_ERR_ARG, "fixed projection rejects fitted configuration");
    cfg.cascades = 0;
    test_check(shadow_is_valid(cfg, TEST_SHADOW_SUN), "finite fixed cube");
    cfg.center = vec_make(NAN, 0, 0);
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "undefined cube centre x");
    cfg.center = vec_make(0, NAN, 0);
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "undefined cube centre y");
    cfg.center = vec_make(0, 0, NAN);
    test_check(!shadow_is_valid(cfg, TEST_SHADOW_SUN), "undefined cube centre z");
}

static void test_shadow_invalid_fit(void)
{
    shadow_cfg_t cfg = TEST_SHADOW_CASCADES;
    shadow_camera_t camera = { .lens = TEST_SHADOW_LENS, .world = mat_identity() };
    camera.world.m[8] = 1;
    camera.world.m[10] = 0;
    test_shadow_reject("forward parallel to right", cfg, camera);
    camera.world.m[8] = 0;
    camera.world.m[9] = 1;
    test_shadow_reject("forward parallel to up", cfg, camera);
    camera.world = mat_identity();
    camera.world.m[MAT_ORDER - 1] = 1;
    test_shadow_reject("projective camera", cfg, camera);
    camera.world = mat_identity();
    camera.world.m[MAT_FLOATS - 1] = 0;
    test_shadow_reject("invalid homogeneous scale", cfg, camera);
    camera.world = mat_identity();
    cfg.cascades = 1;
    test_shadow_reject("single fitted tile", cfg, camera);
    cfg.cascades = SHADOW_MAX_CASCADES;
    cfg.distance_m = TEST_SHADOW_LENS.far_m + 1;
    test_shadow_reject("beyond camera", cfg, camera);
    cfg.distance_m = TEST_SHADOW_LENS.near_m;
    test_shadow_reject("distance equals near plane", cfg, camera);
    cfg.distance_m = nextafterf(TEST_SHADOW_LENS.near_m, TEST_SHADOW_LENS.far_m);
    test_shadow_reject("collapsed intervals", cfg, camera);
    cfg.distance_m = TEST_SHADOW_CASCADES.distance_m;
    cfg.split_blend = NAN;
    test_shadow_reject("nonfinite blend", cfg, camera);
}

static void test_shadow_invalid_lens(void)
{
    shadow_cfg_t cfg = TEST_SHADOW_CASCADES;
    shadow_camera_t camera = {.lens = TEST_SHADOW_LENS, .world = mat_identity()};
    camera.lens.fov_y_rad = 0;
    test_shadow_reject("zero field of view", cfg, camera);
    camera.lens.fov_y_rad = MAT_PI;
    test_shadow_reject("field of view reaches pi", cfg, camera);
    camera.lens.fov_y_rad = 2 * MAT_PI + 1;
    test_shadow_reject("field of view wraps past pi", cfg, camera);
    camera.lens = TEST_SHADOW_LENS;
    camera.lens.aspect = 0;
    test_shadow_reject("zero aspect", cfg, camera);
    camera.lens.aspect = INFINITY;
    test_shadow_reject("infinite aspect", cfg, camera);
    camera.lens.aspect = NAN;
    test_shadow_reject("undefined aspect", cfg, camera);
    camera.lens.aspect = FLT_MAX;
    camera.lens.fov_y_rad = nextafterf(MAT_PI, 0);
#ifdef FE_DIVBYZERO
    /* A later nonfinite slice would also fail, but only after dividing by zero. */
    test_check(feclearexcept(FE_DIVBYZERO) == 0, "clear the division flag");
#endif
    test_shadow_reject("finite aspect rounds the horizontal scale to zero", cfg, camera);
#ifdef FE_DIVBYZERO
    test_check(fetestexcept(FE_DIVBYZERO) == 0, "reject a zero scale before taking its inverse");
#endif
    camera.lens = TEST_SHADOW_LENS;
    camera.lens.far_m = INFINITY;
    test_shadow_reject("infinite far plane", cfg, camera);
}

static void test_shadow_reject(const char *name, shadow_cfg_t cfg, shadow_camera_t camera)
{
    assert(name != NULL);
    shadow_fit_t fit = {0};
    fit.slices[0].far_m = -1;
    shadow_status_t status = shadow_fit(&fit, cfg, TEST_SHADOW_SUN, camera);
    test_check(status == SHADOW_ERR_ARG && fit.slices[0].far_m == -1, name);
}

static void test_shadow_long_range(void)
{
    shadow_cfg_t cfg = TEST_SHADOW_LONG_RANGE;
    mat_perspective_t lens = TEST_SHADOW_LONG_LENS;
    lens.far_m = cfg.distance_m;
    shadow_fit_t fit = {0};
    shadow_camera_t camera = { .lens = lens, .world = mat_identity() };
    shadow_status_t status = shadow_fit(&fit, cfg, vec_up(), camera);
    if (!test_check(status == SHADOW_OK, "long logarithmic shadow range"))
        return;
    /* A million-to-one range advances by sqrt(1000) per split. */
    test_check(fabsf(fit.slices[0].far_m - sqrtf(10)) < TEST_SHADOW_SPLIT_EPS,
               "near logarithmic split");
    test_check(fabsf(fit.slices[1].far_m - 100) < TEST_SHADOW_SPLIT_EPS,
               "middle logarithmic split");
    test_check(fit.slices[3].far_m == cfg.distance_m, "exact shadow distance");
}

static void test_shadow_fixed(void)
{
    shadow_cfg_t cfg = { .center = {.x = 3, .y = 5, .z = 7}, .radius_m = 2, .strength = 1 };
    const vec3_t down = {.y = -4};
    mat4_t clip = mat_identity();
    shadow_status_t status = shadow_projection(&clip, cfg, down);
    if (!test_check(status == SHADOW_OK, "vertical light basis"))
        return;
    test_check(test_near_vec(mat_mul_point(clip, cfg.center), vec_zero()),
               "world centre maps to 0");
    vec3_t far = vec_add(cfg.center, vec_make(0, -cfg.radius_m, 0));
    test_check(test_near_vec(mat_mul_point(clip, far), vec_make(0, 0, 1)), "far light plane");
    vec3_t side = mat_mul_dir(clip, vec_make(0, 0, cfg.radius_m));
    test_check(test_near(vec_length(side), 1) && test_near(side.z, 0), "light-space side plane");
    test_check(!shadow_is_valid(cfg, vec_zero()), "light needs a direction");
    test_check(!shadow_is_valid(cfg, vec_make(1, INFINITY, 0)), "light must be finite");
    cfg.bias = NAN;
    test_check(shadow_projection(&clip, cfg, down) == SHADOW_ERR_ARG, "reject nonfinite bias");
    cfg.bias = 0;
    cfg.radius_m = 0;
    test_check(!shadow_is_valid(cfg, down), "shadow cube needs positive extent");
}

static void test_shadow_history(void)
{
    static renderer_t renderer;
    static scene_t scene;
    scene.count = 3;
    scene_node_t *node = &scene.nodes[0];
    node->generation = 1;
    node->texture.id = 1;
    render_pass_t pass = {.scene = &scene};
    renderer.shadow_clip = mat_identity();
    renderer.queue.count = 1;
    draw_entry_t *caster = &renderer.queue.entries[0];
    *caster = (draw_entry_t){.caster = true, .model = mat_identity(), .radius_m = 1,
                             .mesh = {.vao = 1, .index_count = 3}};
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "no revision redraws");
    pass.env.shadow.cache_revision = 1;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "first cacheable shadow");
    pass.env.shadow.filtered = true;
    pass.env.shadow.bias = 0.1f;
    node->material.tint.x = 1;
    test_check(render_shadow_tiles(&renderer, &pass) == 0, "receiver-only edits reuse depth");
    node->material.blend = SCENE_CUTOUT;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "cutout transition");
    node->material.cutoff = 0.25f;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "cutout threshold");
    node->texture.id++;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "cutout upload");
    caster->mesh.index_count += 3;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "LOD using a shared VAO");
    caster->mesh.vao++;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "new resident mesh");
    node->generation++;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "replaced slot");
    pass.env.shadow.cache_revision++;
    test_check(render_shadow_tiles(&renderer, &pass) == 1, "new contents under old GL names");
    test_shadow_tiles(&renderer, &pass);
    test_shadow_regions(&renderer, &pass);
    test_shadow_slots(&renderer, &pass);
    test_shadow_bounds();
}

static void test_shadow_tiles(renderer_t *renderer, render_pass_t *pass)
{
    shadow_cfg_t *cfg = &pass->env.shadow;
    cfg->cascades = 2;
    cfg->size_px = SHADOW_DEFAULT_SIZE / 2;
    renderer->shadow_fit.slices[0].clip = mat_identity();
    renderer->shadow_fit.slices[1].clip = mat_translate(vec_make(-5, 0, 0));
    test_check(render_shadow_tiles(renderer, pass) == 3, "new layout, same atlas size");
    test_check(render_shadow_tiles(renderer, pass) == 0, "unchanged atlas");
    renderer->shadow_fit.slices[0].clip = mat_translate(vec_make(0, 0.1f, 0));
    test_check(render_shadow_tiles(renderer, pass) == 1, "only first grid shifted");
    draw_entry_t *caster = &renderer->queue.entries[0];
    caster->model = mat_translate(vec_make(5, 0, -100));
    test_check(render_shadow_tiles(renderer, pass) == 3, "move between tiles, near clamped");
    renderer->queue.skin_by_slot[0] = 1;
    test_check(render_shadow_tiles(renderer, pass) == 2, "skinned tile");
    test_check(render_shadow_tiles(renderer, pass) == 2, "palette may have moved in place");
    renderer->queue.skin_by_slot[0] = 0;
    test_check(render_shadow_tiles(renderer, pass) == 2, "return to rigid pose");
    caster->caster = false;
    test_check(render_shadow_tiles(renderer, pass) == 2, "clear last caster from tile");
    caster->caster = true;
    caster->model = mat_translate(vec_make(10, 0, 0));
    test_check(render_shadow_tiles(renderer, pass) == 0, "distant caster outside both tiles");
    cfg->size_px *= 2;
    test_check(render_shadow_tiles(renderer, pass) == 3, "new depth attachment");
    cfg->cache_revision = 0;
    test_check(render_shadow_tiles(renderer, pass) == 3, "cache disabled");
    cfg->cache_revision = 1;
    test_check(render_shadow_tiles(renderer, pass) == 3, "cache re-enabled");
}

static void test_shadow_regions(renderer_t *renderer, render_pass_t *pass)
{
    assert(renderer && pass);
    render_shadow_history_t *history = &renderer->shadow_history;
    shadow_cfg_t *cfg = &pass->env.shadow;
    cfg->size_px = 256;
    cfg->cache_regions = true;
    draw_entry_t *caster = &renderer->queue.entries[0];
    caster->radius_m = 0.125f;
    caster->model = mat_translate(vec_make(-0.5f, 0, 0));
    test_check(render_shadow_tiles(renderer, pass) == 3 && !history->region_mask,
               "resized atlas needs complete tiles");
    caster->model = mat_translate(vec_make(0.5f, 0, 0));
    test_check(render_shadow_tiles(renderer, pass) == 1 && history->region_mask == 1,
               "only the first tile needs a region");
    render_shadow_region_t r = history->regions[0];
    test_check(r.left <= 48 && r.right >= 208 && r.left > 0 && r.right < 256,
               "moving caster includes previous and current position");
    caster->model = mat_translate(vec_make(5, 0, -100));
    test_check(render_shadow_tiles(renderer, pass) == 3 && history->region_mask == 3,
               "both old and new near-clamped cascades need regions");
    test_check(history->regions[0].left > 128 && history->regions[1].left < 128,
               "each tile uses its own local rectangle");
    renderer->queue.count = 0;
    test_check(render_shadow_tiles(renderer, pass) == 2 && history->region_mask == 2,
               "removal keeps the last projected footprint");
    test_check(!render_shadow_tiles(renderer, pass) && !history->region_mask,
               "a clean frame forgets the removed caster");
    renderer->shadow_fit.slices[1].clip = mat_identity();
    test_check(render_shadow_tiles(renderer, pass) == 2 && !history->region_mask,
               "projection change invalidates the entire affected tile");
    ++cfg->cache_revision;
    test_check(render_shadow_tiles(renderer, pass) == 3 && !history->region_mask,
               "unknown resource edits refresh all tiles");
}

static void test_shadow_slots(renderer_t *renderer, render_pass_t *pass)
{
    render_shadow_history_t *history = &renderer->shadow_history;
    pass->env.shadow.cascades = 0;
    draw_entry_t left = renderer->queue.entries[0];
    left.model = mat_translate(vec_make(-0.5f, 0.5f, 0));
    left.node = 2;
    draw_entry_t right = left;
    right.model = mat_translate(vec_make(0.5f, 0, 0));
    right.node = 0;
    draw_entry_t *entries = renderer->queue.entries;
    entries[0] = right;
    entries[1] = left;
    renderer->queue.count = 2;
    test_check(render_shadow_tiles(renderer, pass) == 1, "two sparse caster slots");
    entries[0] = left;
    entries[1] = right;
    test_check(!render_shadow_tiles(renderer, pass), "a queue reorder keeps cached depth");
    entries[0].node = 1;
    test_check(render_shadow_tiles(renderer, pass) == 1 && history->regions[0].right < 128 &&
               history->count == 2, "replace the left caster without touching the right");
    entries[0].model = mat_translate(vec_make(-0.5f, -0.5f, 0));
    test_check(render_shadow_tiles(renderer, pass) == 1 && history->regions[0].bottom <= 48 &&
               history->regions[0].top >= 208, "downward motion covers both caster positions");
    entries[0].model = left.model;
    test_check(render_shadow_tiles(renderer, pass) == 1 && history->regions[0].bottom <= 48 &&
               history->regions[0].top >= 208, "upward motion covers both caster positions");
    renderer->queue.count = 1;
    test_check(render_shadow_tiles(renderer, pass) == 1 && history->regions[0].left > 128 &&
               history->count == 1, "only the removed slot needs repair");
    test_check(!render_shadow_tiles(renderer, pass), "no stale caster after the removal");
}

static void test_shadow_bounds(void)
{
    mat4_t clip = mat_translate(vec_make(0.75f, 0, 0));
    clip.m[MAT_ORDER] = 1;
    render_shadow_region_t r = render_shadow_bounds(clip, 0.25f, 256);
    test_check(r.left <= 178 && r.right == 256 && r.bottom <= 96 && r.top >= 160,
               "sheared caster covers the tile edge");
    clip.m[0] = NAN;
    r = render_shadow_bounds(clip, 0.25f, 256);
    test_check(!r.left && !r.bottom && r.right == 256 && r.top == 256,
               "nonfinite projected extent falls back to the entire tile");
    clip = mat_identity();
    clip.m[2 * MAT_ORDER] = 1;
    r = render_shadow_bounds(clip, 0.25f, 256);
    test_check(r.left <= 83 && r.right >= 173, "caster depth expands the horizontal footprint");
    clip.m[MAT_ORDER - 1] = 0.5f;
    r = render_shadow_bounds(clip, 0.25f, 256);
    test_check(!r.left && !r.bottom && r.right == 256 && r.top == 256,
               "perspective projection falls back to the entire tile");
}
