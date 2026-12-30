/* Differential checks for stable queries and sequential contact resolution. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/spatial.h"
#include "test.h"

enum { TEST_BOXES = 37, TEST_NEAR = 4, TEST_INDEX_LIMIT = 256 };
typedef struct {
    scene_t scene;
    physics_world_t world;
} test_space_t;

/* Query one mesh index with light and swept segment bounds, including tangency. */
static bool test_spatial_queries(void);

/* Compare every suffix against a direct scan, including odd leaf counts and empty slots. */
static bool test_spatial_order(size_t count);

/* Populate two spheres, a box and a trigger before padding the broad phase. */
static bool test_spatial_setup(test_space_t *space, size_t count, bool fixed_box);

/* Compare ordered event payloads and final poses without comparing struct padding. */
static bool test_spatial_equal(const test_space_t *a, const test_space_t *b);

/* A correction of either participant can create an overlap later this same pass. */
static bool test_spatial_contacts(test_space_t *full, test_space_t *small, bool fixed_box);

/* Beyond the index capacity the last body must still collide and separate. */
static bool test_spatial_overflow(test_space_t *space);

void test_spatial_run(void)
{
    test_check(test_spatial_queries(), "a light and a swept segment query the same mesh bounds");
    for (size_t count = 1; count <= TEST_BOXES; ++count)
        test_check(test_spatial_order(count), "hierarchy matches linear scan for every suffix");
    if (PHYSICS_MAX_BODIES < 16 || SCENE_MAX_NODES < 16)
        return;
    test_space_t *spaces = calloc(2, sizeof(*spaces));
    if (!test_check(spaces != NULL, "allocate spatial differential scenarios"))
        return;
    test_check(test_spatial_contacts(spaces, spaces + 1, true),
               "refresh the first body's query after separation");
    test_check(test_spatial_contacts(spaces, spaces + 1, false),
               "refit the second body before another query reaches it");
    if (PHYSICS_MAX_BODIES > (size_t)TEST_INDEX_LIMIT && SCENE_MAX_NODES > (size_t)TEST_INDEX_LIMIT)
        test_check(test_spatial_overflow(spaces), "direct scan includes the first unindexed body");
    free(spaces);
}

static bool test_spatial_queries(void)
{
    spatial_t index = {0};
    spatial_box_t storage[SPATIAL_BOXES_PER_SLOT * 2];
    spatial_box_t mesh, light, sweep;
    vec3_t unit = vec_make(1, 1, 1);
    vec3_t centre = vec_make(3, 0, 0);
    vec3_t bulb = vec_make(5, 0, 0);
    vec3_t start = vec_make(1, 2, 0);
    vec3_t end = vec_make(-4, 2, 0);
    return spatial_init(&index, storage, SPATIAL_BOXES_PER_SLOT * 2, 2) == SPATIAL_OK &&
           spatial_bounds(&mesh, centre, centre, unit) == SPATIAL_OK &&
           spatial_set(&index, 0, &mesh) == SPATIAL_OK &&
           spatial_bounds(&mesh, end, end, unit) == SPATIAL_OK &&
           spatial_set(&index, 1, &mesh) == SPATIAL_OK &&
           spatial_bounds(&light, bulb, bulb, unit) == SPATIAL_OK &&
           spatial_next(&index, light, 0) == 0 && spatial_next(&index, light, 1) == NN_NONE &&
           spatial_bounds(&sweep, start, end, vec_zero()) == SPATIAL_OK &&
           spatial_next(&index, sweep, 0) == 1 &&
           spatial_bounds(&sweep, start, end, unit) == SPATIAL_OK &&
           spatial_bounds(&sweep, start, end, end) == SPATIAL_ERR_ARG &&
           spatial_next(&index, sweep, 0) == 0 && spatial_next(&index, sweep, 1) == 1;
}

static bool test_spatial_order(size_t count)
{
    spatial_t index = {0};
    spatial_box_t slots[SPATIAL_BOXES_PER_SLOT * TEST_BOXES];
    size_t capacity = SPATIAL_BOXES_PER_SLOT * count;
    if (spatial_init(&index, slots, capacity - 1, count) != SPATIAL_ERR_ARG ||
        spatial_init(&index, slots, capacity, count) != SPATIAL_OK)
        return false;
    spatial_box_t invalid = {.high = {NAN, 0, 0}};
    for (size_t i = 0; i < count; ++i) {
        float x = (float)((i * 13) % TEST_BOXES);
        spatial_box_t box = {.low = {x, 0, 0}, .high = {x + 1, 1, 1}};
        if (spatial_set(&index, i, &box) != SPATIAL_OK ||
            spatial_set(&index, i, &invalid) != SPATIAL_ERR_ARG ||
            (i % 4 == 0 && spatial_set(&index, i, NULL) != SPATIAL_OK))
            return false;
    }
    for (size_t q = 0; q < TEST_BOXES; ++q) {
        vec3_t point = vec_make((float)q, 1, 1);
        spatial_box_t region = {point, point};
        size_t expected = NN_NONE;
        for (size_t i = count; i-- > 0;) {
            size_t x = (i * 13) % TEST_BOXES;
            if (i % 4 != 0 && x <= q && q <= x + 1)
                expected = i;
            if (spatial_next(&index, region, i) != expected)
                return false;
        }
    }
    return spatial_set(&index, count, NULL) == SPATIAL_ERR_ARG &&
           spatial_next(&index, invalid, 0) == NN_NONE;
}

static bool test_spatial_setup(test_space_t *space, size_t count, bool fixed_box)
{
    scene_t *scene = &space->scene;
    if (scene_init(scene) != SCENE_OK || physics_init(&space->world, scene) != PHYSICS_OK)
        return false;
    space->world.gravity_mps2 = vec_zero();
    /* Slot 0 hits 1 then reaches 2, or 0 pushes 2 into the path of 1's query.
     * Both bodies in the second contact move, so missing a pass changes the final poses. */
    const float fixed_box_m[] = {0, 0.4f, -1.2f, -0.8f};
    const float fixed_sphere_m[] = {0, 1.6f, 0.4f, -0.8f};
    const float *centres = fixed_box ? fixed_box_m : fixed_sphere_m;
    size_t fixed_slot = fixed_box ? 1 : 0;
    for (size_t i = 0; i < count; ++i) {
        float x = i < TEST_NEAR ? centres[i] : (float)i * 10;
        physics_desc_t desc = {
            .shape = i == 1 ? PHYSICS_SHAPE_AABB : PHYSICS_SHAPE_SPHERE,
            .radius_m = 0.5f, .half_m = {0.5f, 0.5f, 0.5f},
            .inverse_mass = i < 3 && i != fixed_slot ? 1 : 0, .trigger = i == 3
        };
        size_t slot = NN_NONE;
        if (!test_add_root(scene, &desc.node, vec_make(x, 0, 0)) ||
            physics_add(&space->world, &slot, desc) != PHYSICS_OK || slot != i)
            return false;
    }
    return true;
}

static bool test_spatial_equal(const test_space_t *a, const test_space_t *b)
{
    const physics_report_t *left = &a->world.report;
    const physics_report_t *right = &b->world.report;
    if (left->count != right->count || left->overflow != right->overflow)
        return false;
    for (size_t i = 0; i < left->count; ++i) {
        const physics_event_t *x = left->events + i;
        const physics_event_t *y = right->events + i;
        if (x->kind != y->kind || x->a.slot != y->a.slot || x->b.slot != y->b.slot ||
            x->approach_mps != y->approach_mps || memcmp(&x->normal, &y->normal, sizeof(vec3_t)))
            return false;
    }
    for (size_t i = 0; i < TEST_NEAR; ++i) {
        vec3_t p, q;
        if (scene_position(&a->scene, &p, i) != SCENE_OK ||
            scene_position(&b->scene, &q, i) != SCENE_OK || memcmp(&p, &q, sizeof(p)))
            return false;
    }
    return true;
}

static bool test_spatial_contacts(test_space_t *full, test_space_t *small, bool fixed_box)
{
    size_t count = PHYSICS_MAX_BODIES;
    if (count > TEST_INDEX_LIMIT)
        count = TEST_INDEX_LIMIT;
    if (count > SCENE_MAX_NODES)
        count = SCENE_MAX_NODES;
    if (!test_spatial_setup(full, count, fixed_box) ||
        !test_spatial_setup(small, TEST_NEAR, fixed_box))
        return false;
    size_t tests = 0;
    for (size_t i = 0; i < 3; ++i) {
        if (physics_step(&full->world, NULL, 1) != PHYSICS_OK ||
            physics_step(&small->world, NULL, 1) != PHYSICS_OK ||
            !test_spatial_equal(full, small) || small->world.report.count < 2 ||
            full->world.report.pair_tests > small->world.report.pair_tests)
            return false;
        tests += full->world.report.pair_tests;
    }
    return tests > 0;
}

static bool test_spatial_overflow(test_space_t *space)
{
    const size_t last = TEST_INDEX_LIMIT;
    const float radius_m = 0.5f;
    const float spacing_m = 2;
    physics_world_t *world = &space->world;
    scene_t *scene = &space->scene;
    if (scene_init(scene) != SCENE_OK || physics_init(world, scene) != PHYSICS_OK)
        return false;
    world->gravity_mps2 = vec_zero();
    /* Only the final sphere moves. It overlaps the first and misses every other sphere. */
    for (size_t i = 0; i <= last; ++i) {
        float x = i == last ? radius_m : -(float)i * spacing_m;
        physics_desc_t desc = {
            .shape = PHYSICS_SHAPE_SPHERE, .radius_m = radius_m, .inverse_mass = i == last ? 1 : 0
        };
        size_t slot = NN_NONE;
        if (!test_add_root(scene, &desc.node, vec_make(x, 0, 0)) ||
            physics_add(world, &slot, desc) != PHYSICS_OK || slot != i)
            return false;
    }
    if (physics_step(world, NULL, 1) != PHYSICS_OK || world->report.count != 1)
        return false;
    const physics_event_t *hit = &world->report.events[0];
    vec3_t after;
    return !world->report.overflow && world->report.pair_tests >= last * (last + 1) / 2 &&
           hit->kind == PHYSICS_CONTACT && hit->a.slot == 0 && hit->b.slot == last &&
           scene_position(scene, &after, last) == SCENE_OK && after.x > radius_m;
}
