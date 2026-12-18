/* test_indirect.c: an emitter with a known solid angle and a second, nearer blocker. */

#include <math.h>

#include "nn3d/indirect.h"
#include "test.h"

enum { CENTER = (INDIRECT_PROBES / 2) * INDIRECT_TERMS * INDIRECT_CHANNELS };
static const indirect_bake_t GRID = {.spacing_m = 1};
static const indirect_scene_t RED = {
    .count = 1,
    .spheres = {{.center.z = 1, .radius_m = 0.6f, .emission.x = 1}}
};

/* Check the projected directional terms and a completely obscured emitter. */
static void test_indirect_bake(void);

/* Reusing storage must invalidate captured images after a change to the baked light. */
static void test_indirect_revision(void);

/* Reject invalid controls, scene data and grids without damaging an existing bake. */
static void test_indirect_invalid(void);

void test_indirect_run(void)
{
    test_indirect_bake();
    test_indirect_revision();
    test_indirect_invalid();
}

static void test_indirect_bake(void)
{
    indirect_field_t field = {0};
    if (!test_check(indirect_bake(&field, &RED, GRID) == INDIRECT_OK, "red proxy bake"))
        return;
    /* sin(theta) = 0.6, so the sphere occupies (1 - cos(theta))/2 = 10% of the sky.
     * The first directional term is twice that fraction times mean cosine 0.9. */
    const float *red = &field.coefficients[CENTER];
    test_check(fabsf(red[0] - 0.10f) < 0.015f && fabsf(red[3] - 0.18f) < 0.025f,
               "bake projects emitter solid angle and positive Z direction");
    test_check(fabsf(red[1]) < 0.015f && fabsf(red[2]) < 0.015f && red[4] == 0,
               "on-axis red emitter has no green and negligible transverse terms");

    indirect_scene_t scene = RED;
    scene.count = 2;
    scene.spheres[1] = (indirect_sphere_t){.center.z = 0.5f, .radius_m = 0.35f};
    test_check(indirect_bake(&field, &scene, GRID) == INDIRECT_OK && red[0] == 0,
               "nearest opaque sphere hides the red emitter");
    scene.spheres[1].albedo.y = 1;
    indirect_bake_t sun = GRID;
    sun.light_dir.z = 1;
    sun.sun.y = 1;
    test_check(indirect_bake(&field, &scene, sun) == INDIRECT_OK && red[0] == 0 && red[4] > 0,
               "nonemissive blocker bounces green sunlight");
}

static void test_indirect_revision(void)
{
    indirect_field_t field = {0};
    indirect_t lights = {0};
    test_check(indirect_is_valid(NULL) && indirect_is_valid(&lights) &&
               indirect_revision(NULL) == 0 && indirect_revision(&lights) == 0,
               "omitted and zero lighting have no revision");
    if (!test_check(indirect_bake(&field, &RED, GRID) == INDIRECT_OK, "initial cached bake"))
        return;
    lights.field = &field;
    lights.baked = 1;
    uint64_t key = indirect_revision(&lights);
    indirect_field_t copy = field;
    lights.field = &copy;
    lights.scene = RED;
    test_check(key && key == indirect_revision(&lights),
               "unchanged bake at a new address ignores inactive live proxies");
    lights.field = &field;
    indirect_scene_t changed = RED;
    changed.spheres[0].emission.x = 0;
    test_check(indirect_bake(&field, &changed, GRID) == INDIRECT_OK &&
               key != indirect_revision(&lights), "in-place rebake changes the view key");
    key = indirect_revision(&lights);
    lights.live = 1;
    test_check(key != indirect_revision(&lights), "live gain changes the view key");
    key = indirect_revision(&lights);
    lights.reflection = 0.5f;
    test_check(key != indirect_revision(&lights), "reflection mix changes the view key");
    key = indirect_revision(&lights);
    lights.scene.spheres[0].center.z = 2;
    test_check(key != indirect_revision(&lights), "proxy motion changes the view key");
}

static void test_indirect_invalid(void)
{
    indirect_field_t field = {.spacing_m = 1};
    indirect_t lights = {.baked = 1};
    test_check(!indirect_is_valid(&lights), "baked gain needs a field");
    lights.field = &field;
    field.coefficients[INDIRECT_COEFFICIENTS - 1] = NAN;
    test_check(!indirect_is_valid(&lights), "reject a nonfinite field");
    lights.baked = 0;
    lights.live = NAN;
    test_check(!indirect_is_valid(&lights), "reject a nonfinite gain");
    lights.live = 1;
    lights.scene.count = INDIRECT_MAX_SPHERES + 1;
    test_check(!indirect_is_valid(&lights), "reject excess spheres");
    lights.scene = RED;
    lights.scene.spheres[0].radius_m = 0;
    test_check(!indirect_is_valid(&lights), "reject zero radius");
    indirect_bake_t invalid = GRID;
    invalid.spacing_m = INFINITY;
    test_check(indirect_bake(&field, &RED, invalid) == INDIRECT_ERR_ARG &&
               field.spacing_m == 1 && isnan(field.coefficients[INDIRECT_COEFFICIENTS - 1]),
               "reject an infinite grid before writing the output");
}
