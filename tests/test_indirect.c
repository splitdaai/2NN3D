/* test_indirect.c: an emitter with a known solid angle and a second, nearer blocker. */

#include <math.h>
#include <string.h>

#include "nn3d/indirect.h"
#include "test.h"

enum { CENTER = (INDIRECT_PROBES / 2) * INDIRECT_TERMS * INDIRECT_CHANNELS };
static const indirect_bake_t GRID = {.spacing_m = 1};
static const indirect_scene_t RED = {
    .count = 1,
    .spheres = {{.center.z = 1, .radius_m = 0.6f, .emission.x = 1}}
};
static const indirect_scene_t GREEN = {
    .count = 1,
    .spheres = {{.center.z = 1, .radius_m = 0.5f, .albedo.y = 1}}
};

typedef struct {
    float *component;
    float value;
    const char *name;
} indirect_change_t;

/* Check the projected directional terms and a completely obscured emitter. */
static void test_indirect_bake(void);

/* Reusing storage must invalidate captured images after a change to the baked light. */
static void test_indirect_revision(void);

/* Only active world-space proxy values affect live lighting revisions. */
static void test_indirect_proxy_key(void);

/* Reject invalid controls, scene data and grids without damaging an existing bake. */
static void test_indirect_invalid(void);

/* Check generation-safe attachments with a rotating parent. */
static void test_indirect_attachment(void);

/* Reject bad attachments atomically and ignore dormant references. */
static void test_indirect_attachment_errors(void);

/* Exercise the exit root and the documented X-major probe order. */
static void test_indirect_probes(void);

/* Exercise valid and invalid control and geometry boundaries. */
static void test_indirect_limits(void);

/* A moving source must finish one coherent sweep even under single-probe budgets. */
static void test_indirect_sweep(void);

/* Each edit to a lamp or the sun must independently restart a completed sweep. */
static void test_indirect_source_key(void);

/* Check one-bounce transport from point lights and a narrow spot onto a green proxy. */
static void test_indirect_local(void);

/* Changes of volume discard old lighting, malformed snapshots preserve current work. */
static void test_indirect_invalidations(void);

void test_indirect_run(void)
{
    test_indirect_sweep();
    test_indirect_source_key();
    test_indirect_local();
    test_indirect_invalidations();
    test_indirect_bake();
    test_indirect_revision();
    test_indirect_proxy_key();
    test_indirect_invalid();
    test_indirect_attachment();
    test_indirect_attachment_errors();
    test_indirect_probes();
    test_indirect_limits();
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
    scene.spheres[0] = scene.spheres[1];
    scene.spheres[1] = RED.spheres[0];
    test_check(indirect_bake(&field, &scene, GRID) == INDIRECT_OK && red[0] == 0,
               "nearest blocker still wins when listed first");
    scene.spheres[0].albedo.y = 1;
    indirect_bake_t sun = GRID;
    sun.light_dir.z = 1;
    sun.sun.y = 1;
    test_check(indirect_bake(&field, &scene, sun) == INDIRECT_OK && red[0] == 0 && red[4] > 0,
               "nonemissive blocker bounces green sunlight");
    indirect_field_t scaled;
    sun.light_dir.z = 2;
    test_check(indirect_bake(&scaled, &scene, sun) == INDIRECT_OK &&
               memcmp(field.coefficients, scaled.coefficients, sizeof(field.coefficients)) == 0,
               "bake normalizes incoming sunlight");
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
    copy.center.y = 1;
    test_check(key != indirect_revision(&lights), "grid centre changes the key");
    copy = field;
    copy.spacing_m = 2;
    test_check(key != indirect_revision(&lights), "grid spacing changes the key");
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
}

static void test_indirect_proxy_key(void)
{
    indirect_t lights = {.scene = RED, .live = 1};
    uint64_t key = indirect_revision(&lights);
    lights.scene.spheres[1] = RED.spheres[0];
    test_check(key == indirect_revision(&lights), "unused storage ignored");
    lights.scene.spheres[0].center.x = -0.0f;
    test_check(key == indirect_revision(&lights), "signed zeros match");
    lights.scene.spheres[0].emission.x = 0;
    test_check(key != indirect_revision(&lights), "emission changes the key");
    lights.scene = RED;
    lights.scene.spheres[0].albedo.x = 1;
    test_check(key != indirect_revision(&lights), "albedo changes the key");
    lights.scene = RED;
    lights.scene.spheres[0].radius_m = 1;
    test_check(key != indirect_revision(&lights), "radius changes the key");
    lights.scene = RED;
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

static void test_indirect_attachment(void)
{
    scene_t scene;
    size_t parent = NN_NONE;
    size_t child = NN_NONE;
    indirect_t light = {.live = 1, .scene = RED};
    indirect_t world;
    light.scene.spheres[0].attached = true;
    const vec3_t turn = {0, 1.570796327f, 0};
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &parent, vec_make(1, 0, 0)) &&
                    scene_set_euler(&scene, parent, turn) == SCENE_OK &&
                    scene_add(&scene, &child, parent) == SCENE_OK &&
                    scene_set_position(&scene, child, vec_make(0, 1, 0)) == SCENE_OK &&
                    scene_capture_ref(&scene, &light.scene.spheres[0].node, child) == SCENE_OK,
                    "construct a parented light"))
        return;
    scene_update(&scene);
    if (!test_check(indirect_resolve(&light, &scene, &world) == INDIRECT_OK &&
                    world.scene.count == 1 && !world.scene.spheres[0].attached &&
                    test_near_vec(world.scene.spheres[0].center, vec_make(2, 1, 0)),
                    "local centre follows parent rotation and translation"))
        return;
    uint64_t key = indirect_revision(&world);
    scene_set_position(&scene, child, vec_zero());
    scene_update(&scene);
    test_check(indirect_resolve(&light, &scene, &world) == INDIRECT_OK &&
               indirect_revision(&world) != key, "motion invalidates cached views");
    light.scene.count = 2;
    light.scene.spheres[1] = RED.spheres[0];
    test_check(scene_remove(&scene, child) == SCENE_OK &&
               scene_add(&scene, &child, parent) == SCENE_OK &&
               indirect_resolve(&light, &scene, &world) == INDIRECT_OK &&
               world.scene.count == 1 && world.scene.spheres[0].center.z == 1,
               "skip stale attachments while keeping later world spheres");
}

static void test_indirect_attachment_errors(void)
{
    scene_t scene;
    size_t node = NN_NONE;
    indirect_t light = {.live = 1, .scene = RED};
    indirect_sphere_t *sphere = &light.scene.spheres[0];
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &node, vec_make(2e6f, 0, 0)) &&
                    scene_capture_ref(&scene, &sphere->node, node) == SCENE_OK,
                    "capture a distant proxy node"))
        return;
    scene_update(&scene);
    const float sentinel = 0.75f;
    indirect_t world = {.reflection = sentinel};
    light.live = 1.5f;
    test_check(indirect_resolve(&light, &scene, &world) == INDIRECT_ERR_ARG &&
               world.reflection == sentinel, "reject invalid gain before writing");
    light.live = 1;
    sphere->attached = true;
    test_check(indirect_resolve(&light, &scene, &world) == INDIRECT_ERR_ARG &&
               world.reflection == sentinel, "reject distant world centre before writing");
    indirect_field_t field = {.spacing_m = sentinel};
    test_check(indirect_bake(&field, &light.scene, GRID) == INDIRECT_ERR_ARG &&
               field.spacing_m == sentinel, "reject unresolved bake without changing field");
    sphere->attached = false;
    test_check(indirect_resolve(&light, &scene, &world) == INDIRECT_OK &&
               world.scene.count == 1 &&
               test_near_vec(world.scene.spheres[0].center, sphere->center),
               "a dormant reference leaves the world centre unchanged");
}

static void test_indirect_probes(void)
{
    indirect_scene_t scene = RED;
    indirect_field_t field;
    const size_t stride = INDIRECT_TERMS * INDIRECT_CHANNELS;
    const float *red = &field.coefficients[CENTER];
    scene.spheres[0].radius_m = 4;
    test_check(indirect_bake(&field, &scene, GRID) == INDIRECT_OK &&
               test_near(red[0], 1) && fabsf(red[1]) < 0.001f &&
               fabsf(red[2]) < 0.001f && fabsf(red[3]) < 0.001f,
               "enclosed probe sees uniform emission");
    scene = RED;
    scene.spheres[0].center = vec_make(2, 0, 0);
    test_check(indirect_bake(&field, &scene, GRID) == INDIRECT_OK &&
               red[stride] > red[3 * stride] && red[stride] > red[9 * stride],
               "probe 14 is closer to the positive X emitter than probes 16 and 22");
}

static void test_indirect_limits(void)
{
    indirect_field_t field = {.spacing_m = 1};
    indirect_t lights = {.baked = 1, .field = &field};
    float *gains[] = {&lights.baked, &lights.live, &lights.reflection};
    for (size_t i = 0; i < sizeof(gains) / sizeof(gains[0]); ++i) {
        *gains[i] = 1.5f;
        test_check(!indirect_is_valid(&lights), "reject gain above one");
        *gains[i] = -0.1f;
        test_check(!indirect_is_valid(&lights), "reject negative gain");
        *gains[i] = 1;
    }
    field.spacing_m = 0;
    test_check(!indirect_is_valid(&lights), "reject zero spacing");
    field.spacing_m = 1;
    field.center.z = 2e6f;
    test_check(!indirect_is_valid(&lights), "reject distant field");
    field.center.z = 0;
    lights.scene.count = INDIRECT_MAX_SPHERES;
    for (size_t i = 0; i < lights.scene.count; ++i)
        lights.scene.spheres[i] = RED.spheres[0];
    test_check(indirect_is_valid(&lights), "accept full proxy capacity");
    lights.scene.spheres[0].albedo.y = 1.5f;
    test_check(!indirect_is_valid(&lights), "reject excess albedo");
    lights.scene = RED;
    lights.scene.spheres[0].emission.z = -1;
    test_check(!indirect_is_valid(&lights), "reject negative emission");
    indirect_bake_t sun = GRID;
    sun.sun.y = -1;
    field.coefficients[0] = 1;
    indirect_field_t before = field;
    test_check(indirect_bake(&field, &RED, sun) == INDIRECT_ERR_ARG &&
               memcmp(&field, &before, sizeof(field)) == 0, "reject negative sun before writing");
    lights.scene = RED;
    lights.scene.spheres[0].radius_m = 0;
    test_check(indirect_bake(&field, &lights.scene, GRID) == INDIRECT_ERR_ARG &&
               memcmp(&field, &before, sizeof(field)) == 0, "reject invalid bake scene atomically");
}

static void test_indirect_sweep(void)
{
    indirect_probes_t probes = {0};
    indirect_source_t source = {.grid = GRID, .scene = RED};
    indirect_field_t reference = {0};
    test_check(indirect_bake(&reference, &RED, GRID) == INDIRECT_OK, "reference full sweep");
    for (size_t i = 0; i < INDIRECT_PROBES - 1; ++i) {
        test_check(indirect_refresh(&probes, &source, 1) == INDIRECT_OK &&
                   probes.next_probe == i + 1 && probes.field.spacing_m == 0,
                   "bounded work never exposes an incomplete field");
        source.scene.spheres[0].center.x += 0.01f;
    }
    test_check(indirect_refresh(&probes, &source, SIZE_MAX) == INDIRECT_OK &&
               probes.next_probe == 0 && !memcmp(probes.field.coefficients,
               reference.coefficients, sizeof(reference.coefficients)),
               "a sweep captures its first input and stops at the boundary");
    indirect_t sample = {.field = &probes.field, .baked = 1};
    uint64_t original = indirect_revision(&sample);
    test_check(indirect_refresh(&probes, &source, 4) == INDIRECT_OK &&
               probes.next_probe == 4 && original == indirect_revision(&sample),
               "a moving source leaves the current image key intact while tracing");
    test_check(indirect_refresh(&probes, &source, 0) == INDIRECT_OK &&
               probes.next_probe == 4, "zero probes pauses work");
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               original != indirect_revision(&sample), "publish a changed image key");
    test_check(indirect_refresh(&probes, &source, 1) == INDIRECT_OK &&
               probes.next_probe == 0, "unchanged source skips tracing");
}

static void test_indirect_source_key(void)
{
    indirect_source_t source = {
        .grid = {.spacing_m = 1, .sun = {1, 1, 1}, .light_dir.z = 1},
        .scene = GREEN, .light_count = 1,
        .lights = {{.type = LIGHT_SPOT, .color = {1, 1, 1}, .range_m = 4, .intensity = 1,
                    .direction.z = 1, .inner_rad = 0.1f, .outer_rad = 0.3f}}
    };
    indirect_probes_t finished = {0};
    if (!test_check(indirect_refresh(&finished, &source, INDIRECT_PROBES) == INDIRECT_OK &&
                    finished.field.spacing_m > 0 && !finished.next_probe, "finish lit sweep"))
        return;
    indirect_source_t changed = source;
    if (!test_check(indirect_refresh(&finished, &changed, 1) == INDIRECT_OK &&
                    finished.next_probe == 0, "identical lamp and sun reuse the field"))
        return;
    light_t *lamp = changed.lights;
    const indirect_change_t edits[] = {
        {&lamp->position.x, 1, "lamp position restarts sweep"},
        {&lamp->color.y, 0, "lamp colour restarts sweep"},
        {&lamp->intensity, 2, "lamp intensity restarts sweep"},
        {&lamp->range_m, 2, "lamp range restarts sweep"},
        {&lamp->direction.y, 1, "spot direction restarts sweep"},
        {&lamp->inner_rad, 0.2f, "inner angle restarts sweep"},
        {&lamp->outer_rad, 0.4f, "outer angle restarts sweep"},
        {&changed.grid.sun.y, 0, "sun colour restarts sweep"},
        {&changed.grid.light_dir.x, 1, "sun direction restarts sweep"}
    };
    for (size_t i = 0; i < sizeof(edits) / sizeof(edits[0]); ++i) {
        indirect_probes_t probes = finished;
        changed = source;
        *edits[i].component = edits[i].value;
        test_check(indirect_refresh(&probes, &changed, 1) == INDIRECT_OK &&
                   probes.next_probe == 1, edits[i].name);
    }
}

static void test_indirect_local(void)
{
    indirect_probes_t probes = {0};
    indirect_source_t source = {
        .grid = GRID, .scene = GREEN, .light_count = 1,
        .lights = {{.color = {1, 1, 1}, .range_m = 2, .intensity = 1}}
    };
    const float *center = &probes.field.coefficients[CENTER];
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               center[0] == 0 && center[4] > 0 && center[8] == 0 && center[7] > 0,
               "a white point bounces only green towards the probe");
    float green = center[4];
    light_t *lamp = source.lights;
    lamp->type = LIGHT_SPOT;
    lamp->direction.z = -1;
    lamp->outer_rad = 0.25f;
    lamp->inner_rad = 0.12f;
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               center[4] == 0, "spot pointing away gives no bounce");
    lamp->direction.z = 1e-35f;
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               center[4] > 0 && center[4] < green, "narrow spot lights only part of proxy");
    lamp->range_m = 0.1f;
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               center[4] == 0, "short reach cannot light the surface");
    *lamp = (light_t){.position.z = 2, .color = {1, 1, 1}, .range_m = 4, .intensity = 1};
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               center[4] == 0, "a lamp behind the proxy cannot subtract light");
    source.light_count = 2;
    source.lights[1] = *lamp;
    source.lights[1].position.z = 0;
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK &&
               center[4] > 0, "a second lamp lights the front of the proxy");
}

static void test_indirect_invalidations(void)
{
    indirect_probes_t probes = {0};
    indirect_source_t source = {.grid = GRID, .scene = RED};
    test_check(indirect_refresh(&probes, &source, INDIRECT_PROBES) == INDIRECT_OK,
               "fill the original volume");
    source.grid.center.x = 10;
    test_check(indirect_refresh(&probes, &source, 3) == INDIRECT_OK &&
               probes.next_probe == 3 && probes.field.spacing_m == 0,
               "moving the volume drops stale lighting before the first new row");
    source.grid.spacing_m = 3;
    test_check(indirect_refresh(&probes, &source, 1) == INDIRECT_OK &&
               probes.next_probe == 1, "a spacing change restarts work");
    source.light_count = INDIRECT_MAX_LIGHTS + 1;
    test_check(indirect_refresh(&probes, &source, 4) == INDIRECT_ERR_ARG &&
               probes.next_probe == 1, "reject excess lamps before accessing storage");
    source.light_count = 1;
    source.lights[0] = (light_t){.range_m = 1, .intensity = INFINITY};
    test_check(indirect_refresh(&probes, &source, 4) == INDIRECT_ERR_ARG &&
               probes.next_probe == 1, "bad lamp does not consume pending work");
    source.light_count = 0;
    source.scene.spheres[0].attached = true;
    test_check(indirect_refresh(&probes, &source, 4) == INDIRECT_ERR_ARG &&
               probes.next_probe == 1, "unresolved attachment cannot enter the field");
    test_check(indirect_refresh(&probes, NULL, 1) == INDIRECT_ERR_ARG &&
               indirect_refresh(NULL, &source, 1) == INDIRECT_ERR_ARG, "require both pointers");
}
