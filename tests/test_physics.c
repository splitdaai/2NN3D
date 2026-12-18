/* test_physics.c: terrain contact, pair separation, and physics error paths. */

#include <math.h>

#include "nn3d/replay.h"
#include "test.h"

enum {
    PHYSICS_TEST_DROP_STEPS = 180,
    PHYSICS_TEST_SLOPE_GRID = 4,
    PHYSICS_TEST_PAIRS = 3,
    PHYSICS_TEST_CROSS_STEPS = 8,
    PHYSICS_TEST_CROSS_ENTER = 3,
    PHYSICS_TEST_CROSS_EXIT = 6,
    PHYSICS_TEST_HALF_ULP = -53,
    PHYSICS_TEST_HISTORY = 3,
    PHYSICS_TEST_RECORDS = PHYSICS_TEST_HISTORY + 1
};

static const uint64_t PHYSICS_TEST_WRAP = UINT16_MAX;
static const float PHYSICS_TEST_STEP_S = 1.0f / 60.0f;
static const float PHYSICS_TEST_RADIUS_M = 0.5f;
static const float PHYSICS_TEST_RISER_X_M = 1.48f;
static const float PHYSICS_TEST_STAIR_X_M = 1.51f;
static const float PHYSICS_TEST_STEP_LIMIT_M = 0.25f;
static const float PHYSICS_TEST_LOW_STEP_M = 0.2f;
static const float PHYSICS_TEST_HIGH_STEP_M = 0.3f;
static const float PHYSICS_TEST_HALF = 0.5f;
static const float PHYSICS_TEST_DROP_Y = 3.0f;
static const float PHYSICS_TEST_PAIR_X = 0.6f;
static const float PHYSICS_TEST_SEPARATION_M = 0.99f;
static const float PHYSICS_TEST_FRICTION = 0.2f;
static const float PHYSICS_TEST_SLOPE_CELL_M = 2.0f;
static const float PHYSICS_TEST_WALKABLE_Y = 0.7f;
static const float PHYSICS_TEST_GROUND_CELL_M = 8.0f;

static const float PHYSICS_TEST_REST_MPS = 0.01f;
static const float PHYSICS_TEST_CROSS_STEP_S = 0.25f;
static const float PHYSICS_TEST_CROSS_MPS = 2.0f;
static const float PHYSICS_TEST_CROSS_START_M = -2.0f;
static const float PHYSICS_TEST_IMPACT_MPS = 4.0f;
static const float PHYSICS_TEST_PAIR_SHARE = 0.5f;
static const float PHYSICS_TEST_GRAZE_M = 0.01f;
static const float PHYSICS_TEST_TIE_M = 0.05f;

/* Share large fixtures across serial event tests without using the WebAssembly stack. */
static scene_t test_physics_report_scene;
static physics_world_t test_physics_report_world;

/* Two overlapping shapes that one step must push apart. */
typedef struct {
    physics_shape_t shape_a;
    physics_shape_t shape_b;
    const char *name;
} physics_pair_t;

static const physics_pair_t PHYSICS_TEST_PAIR_CASES[PHYSICS_TEST_PAIRS] = {
    { PHYSICS_SHAPE_SPHERE, PHYSICS_SHAPE_SPHERE, "sphere pair separates" },
    { PHYSICS_SHAPE_AABB, PHYSICS_SHAPE_AABB, "aabb pair separates" },
    { PHYSICS_SHAPE_SPHERE, PHYSICS_SHAPE_AABB, "sphere and aabb separate" }
};

/* A step attempt starts just short of the face, with no support below the sphere. */
typedef struct {
    float height;
    vec3_t velocity;
    float expected_vx;
    float expected_y;
    const char *name;
} physics_riser_case_t;

/* One second of motion with no gravity and a half-metre sphere. */
typedef struct {
    vec3_t start;
    vec3_t speed;
    vec3_t end;
    vec3_t remaining;
    const char *name;
} physics_bound_case_t;

/* Adds a unit-mass body of one shape with the test radius or half extent. */
static bool test_physics_add(physics_world_t *world, size_t *out_body, size_t node,
                             physics_shape_t shape);

/* Stop at each face, slide, and bring an outside body back into the rectangle. */
static void test_physics_bounds(void);

/* Resolve pair separation within a box's available space, then remove its bound. */
static void test_physics_bound_pair(void);

/* A sphere dropped on flat ground comes to rest on it. */
static void test_physics_drop(void);

/* The mesh diagonal supports dynamic bodies while an embedded static box stays put. */
static void test_physics_diagonal(void);

/* An embedded sphere must rise vertically even when the smoothed normal points uphill. */
static void test_physics_slope(void);

/* A steep face blocks uphill ground motion without converting it into a jump. */
static void test_physics_steep_approach(void);

/* A falling box cannot drive the lower box into the floor, even on the impact tick. */
static void test_physics_stack(void);

/* A sideways separation onto higher ground must use the new horizontal position. */
static void test_physics_uphill(void);

/* One overlapping pair ends a step apart. */
static void test_physics_separate(physics_pair_t pair);

/* A manually placed box blocks a sphere at the same face a segment hits. */
static void test_physics_manual_box(void);

/* A moving root keeps its manual basis across steps until it switches back to TRS. */
static void test_physics_manual_motion(void);

/* Bad pointers, bad indices, a full world, and a parented body. */
static void test_physics_errors(void);

/* A retained body cannot resolve to a later occupant of the same slot. */
static void test_physics_reference(void);

/* A body cannot move or intersect a replacement for its original scene node. */
static void test_physics_stale_node(void);

/* Per-step gravity affects only the requesting body and resets on the next step. */
static void test_physics_gravity(void);
/* A driven body may step up onto a low box only with space for the raised shape. */
static void test_physics_stair(physics_shape_t shape, float height, bool ceiling);
/* A sphere can project over a step while its lower surface still clears the edge. */
static void test_physics_riser(void);

/* Try one approach and check all three components of velocity and position. */
static void test_physics_approach(physics_riser_case_t attempt);

/* Triggers use the same mesh diagonal as solid contacts, even for static bodies. */
static void test_physics_trigger_mesh(void);

/* The event reflects the direction of the impulse on very steep ground. */
static void test_physics_steep(void);

/* Replay a two-sphere impact, optionally consuming the report. */
static uint64_t test_physics_impact_hash(bool inspect);

/* The report is observational and cannot change the replay hash. */
static void test_physics_impact(void);

/* Check one entry, exit or quiet tick of the moving sphere. */
static void test_physics_crossing(size_t body, size_t sensor, size_t tick, vec3_t velocity);

/* Trigger crossings do not alter motion. Removal forgets outstanding overlaps. */
static void test_physics_trigger(void);

/* Removing an occupant releases the trigger pair without a synthetic end. */
static void test_physics_trigger_reuse(size_t body, size_t node);

/* Reusing a pair row for another role must preserve just the continuing overlaps. */
static void test_physics_trigger_roles(void);

/* A trigger on either side of a stair crossing never grants support or blocks movement. */
static void test_physics_trigger_stair(float height, bool moving_trigger);

/* Switching to a sensor over terrain releases ground support immediately. */
static void test_physics_trigger_ground(void);

/* Overflow is visible and does not lose the state of undisclosed overlaps. */
static void test_physics_overflow(void);

/* Select hits against active manual transforms. Reused slots invalidate both results. */
static void test_physics_queries(void);

/* A segment pointing away from the sphere or passing beside it must miss. */
static void test_physics_sphere_misses(size_t box);

/* Negative clearance is invalid and leaves both cast outputs intact. */
static void test_physics_clearance(nn_ref_t sphere);

/* Try a real guard slot before the null count probe so a stray write has a name. */
static void test_physics_count_probe(physics_sphere_t query);

/* Distinguish a hit at fraction one from a miss, including stationary casts. */
static void test_physics_endpoints(size_t sphere, size_t far_slot, size_t near_slot);

/* Touch both shapes, then move a box corner just beyond the overlap sphere. */
static nn_ref_t test_physics_overlaps(size_t box, size_t far_slot, size_t near_slot, nn_ref_t old);

/* A grazing cast must include the last point without changing exact slot ties. */
static void test_physics_grazing_cast(void);

/* Check the conservative travel bound when two tiny offsets add up to a hit. */
static void test_physics_guard(size_t box, size_t sphere, size_t second);

/* A manual trigger samples the current position even before a scene update. */
static void test_physics_manual_trigger(void);

/* Read nearest hits before and after ignoring the foreground node. */
static nn_ref_t test_physics_closest(size_t sphere, size_t far_slot, size_t near_slot);

/* The first slot wins an equal-distance box entry and sphere tangent. */
static void test_physics_tie(size_t first);

/* The reported surface normal follows the smoothed velocity response on a mild slope. */
static void test_physics_slope_event(const physics_world_t *world, const terrain_t *terrain);

/* Rewind a moving collider over a short bounded history and replace its slot. */
static void test_physics_rewind(void);

/* Query a previous allocation and preserve output sentinels on invalid time. */
static void test_physics_past(const physics_history_t *history, nn_ref_t old, nn_ref_t current);

/* Preserve the order and exact trigger flags of a past tied pair. */
static void test_physics_recorded_order(void);

void test_physics_run(void)
{
    test_physics_bounds();
    test_physics_rewind();
    test_physics_recorded_order();
    test_physics_stale_node();
    test_physics_reference();
    test_physics_manual_box();
    test_physics_manual_motion();
    test_physics_drop();
    test_physics_trigger_mesh();
    test_physics_steep();
    test_physics_impact();
    test_physics_trigger();
    test_physics_trigger_roles();
    test_physics_trigger_ground();
    test_physics_trigger_stair(PHYSICS_TEST_LOW_STEP_M, false);
    test_physics_trigger_stair(PHYSICS_TEST_HIGH_STEP_M, false);
    test_physics_trigger_stair(PHYSICS_TEST_LOW_STEP_M, true);
    test_physics_trigger_stair(PHYSICS_TEST_HIGH_STEP_M, true);
    test_physics_overflow();
    test_physics_queries();
    test_physics_grazing_cast();
    test_physics_manual_trigger();
    test_physics_diagonal();
    test_physics_slope();
    test_physics_steep_approach();
    test_physics_stack();
    test_physics_uphill();
    for (size_t idx = 0; idx < (size_t)PHYSICS_TEST_PAIRS; idx++)
        test_physics_separate(PHYSICS_TEST_PAIR_CASES[idx]);
    test_physics_errors();
    test_physics_gravity();
    test_physics_stair(PHYSICS_SHAPE_SPHERE, PHYSICS_TEST_LOW_STEP_M, false);
    test_physics_stair(PHYSICS_SHAPE_SPHERE, PHYSICS_TEST_HIGH_STEP_M, false);
    test_physics_stair(PHYSICS_SHAPE_AABB, PHYSICS_TEST_LOW_STEP_M, false);
    test_physics_stair(PHYSICS_SHAPE_AABB, PHYSICS_TEST_HIGH_STEP_M, false);
    test_physics_stair(PHYSICS_SHAPE_AABB, PHYSICS_TEST_LOW_STEP_M, true);
    test_physics_riser();
}

static void test_physics_bounds(void)
{
    static const physics_bound_case_t cases[] = {
        {{0, 0, 0}, {-8, 1, 2}, {-2, 1, 2}, {0, 1, 2}, "slide at minimum X"},
        {{0, 0, 0}, {3, -1, 0}, {3, -1, 0}, {0, -1, 0}, "stop exactly at maximum X"},
        {{0, 0, 0}, {1, 0, -8}, {1, 0, -4}, {1, 0, 0}, "slide at minimum Z"},
        {{0, 0, 0}, {0, 0, 8}, {0, 0, 5}, {0, 0, 0}, "stop at maximum Z"},
        {{-9, 1, 9}, {0, 0, 0}, {-2, 1, 5}, {0, 0, 0}, "move an outside body inside"},
        {{9, 0, -9}, {-1, 0, 2}, {2, 0, -2}, {-1, 0, 2}, "retain inward motion"},
        {{0, 0, 0}, {8, 0, -8}, {3, 0, -4}, {0, 0, 0}, "stop at a corner"}
    };
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t node = NN_NONE;
    size_t id = NN_NONE;
    physics_bounds_t bounds = {.min_x = -2.5f, .max_x = 3.5f, .min_z = -4.5f, .max_z = 5.5f};
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &node, vec_zero()) &&
                    test_physics_add(world, &id, node, PHYSICS_SHAPE_SPHERE) &&
                    physics_set_bounds(world, id, &bounds) == PHYSICS_OK, "bound a sphere"))
        return;
    world->gravity_mps2 = vec_zero();
    bounds.max_z = bounds.min_z;
    test_check(physics_set_bounds(world, id, &bounds) == PHYSICS_ERR_ARG, "reject a narrow Z");
    bounds.max_z = INFINITY;
    test_check(physics_set_bounds(world, id, &bounds) == PHYSICS_ERR_ARG, "reject infinity");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const physics_bound_case_t *row = &cases[i];
        test_check(scene_set_position(scene, node, row->start) == SCENE_OK &&
                   physics_set_velocity(world, id, row->speed) == PHYSICS_OK &&
                   physics_step(world, NULL, 1) == PHYSICS_OK && world->report.count == 0 &&
                   test_near_vec(scene->nodes[node].position, row->end) &&
                   test_near_vec(world->bodies[id].velocity_mps, row->remaining), row->name);
    }
    test_physics_bound_pair();
}

static void test_physics_bound_pair(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    physics_desc_t box = {
        .shape = PHYSICS_SHAPE_AABB, .half_m = {1, 1, 0.5f}, .inverse_mass = 1
    };
    physics_desc_t wall = {.shape = PHYSICS_SHAPE_AABB, .half_m = {1, 1, 1}};
    physics_bounds_t bounds = {.min_x = -2, .max_x = 2, .min_z = -1, .max_z = 1};
    size_t id = NN_NONE;
    size_t fixed = NN_NONE;
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &box.node, vec_zero()) &&
                    physics_add(world, &id, box) == PHYSICS_OK, "free box"))
        return;
    world->gravity_mps2 = vec_zero();
    vec3_t speed = vec_make(3, 0, 3);
    test_check(physics_set_velocity(world, id, speed) == PHYSICS_OK &&
               physics_step(world, NULL, 1) == PHYSICS_OK &&
               test_near_vec(scene->nodes[box.node].position, speed), "no bound by default");
    if (!test_check(physics_set_bounds(world, id, &bounds) == PHYSICS_OK &&
                    test_add_root(scene, &wall.node, vec_make(-0.5f, 0, 0.5f)) &&
                    physics_add(world, &fixed, wall) == PHYSICS_OK, "box at the edge"))
        return;
    test_check(physics_set_bounds(world, fixed, &bounds) == PHYSICS_ERR_ARG,
               "static placements stay fixed");
    test_check(physics_step(world, NULL, 1) == PHYSICS_OK && world->report.count == 1 &&
               test_near_vec(scene->nodes[box.node].position, vec_make(1, 0, 0.5f)),
               "separation respects each box half extent");
    test_check(physics_set_bounds(world, id, NULL) == PHYSICS_OK &&
               physics_set_velocity(world, id, speed) == PHYSICS_OK &&
               physics_step(world, NULL, 1) == PHYSICS_OK &&
               test_near_vec(scene->nodes[box.node].position, vec_make(4, 0, 3.5f)),
               "clearing the bound restores free motion");
}

static void test_physics_riser(void)
{
    static const physics_riser_case_t cases[] = {
        {0.2f, {0, 0, 0}, 0, 0.5f, "standing still beside a low step"},
        {0.2f, {0, 0, 2}, 0, 0.5f, "passing along a low step"},
        {0.2f, {-1, 0, 0}, -1, 0.5f, "backing away from a low step"},
        {0.2f, {3, 0, 2}, 3, 0.7f, "approaching a low step"},
        {0.3f, {3, 0, 2}, 0, 0.5f, "sliding along a high step"},
        {0.3f, {4, 0, 0}, 0, 0.5f, "a high step cannot launch the sphere"},
        {0.3f, {4, -1, 0}, 0, 0.5f, "blocked approach preserves descent"},
        {0.3f, {3, 1, 2}, 0, 0.5f, "sliding preserves ascent"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        test_physics_approach(cases[i]);
}

static void test_physics_approach(physics_riser_case_t attempt)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    float half = attempt.height * PHYSICS_TEST_HALF;
    size_t node = NN_NONE;
    size_t id = NN_NONE;
    size_t obstacle = NN_NONE;
    physics_desc_t box = {.shape = PHYSICS_SHAPE_AABB, .half_m = {1, half, 1}};
    vec3_t start = vec_make(0, PHYSICS_TEST_RADIUS_M, 0);
    vec3_t centre = vec_make(PHYSICS_TEST_RISER_X_M, half, 0);
    bool ready = scene_init(&scene) == SCENE_OK && physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &node, start)
              && test_physics_add(&world, &id, node, PHYSICS_SHAPE_SPHERE)
              && test_add_root(&scene, &box.node, centre)
              && physics_add(&world, &obstacle, box) == PHYSICS_OK;
    if (!test_check(ready, "riser setup"))
        return;
    physics_body_t *body = &world.bodies[id];
    body->on_ground = true;
    body->velocity_mps = attempt.velocity;
    body->motion = (physics_motion_t){
        .step_height_m = PHYSICS_TEST_STEP_LIMIT_M, .follow_ground = true, .own_friction = true
    };
    if (!test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK, "move"))
        return;
    vec3_t expected = attempt.velocity;
    expected.x = attempt.expected_vx;
    vec3_t delta = vec_scale(expected, PHYSICS_TEST_STEP_S);
    vec3_t p = scene.nodes[node].position;
    vec3_t v = body->velocity_mps;
    test_check(test_near(p.x, delta.x) && test_near(p.z, delta.z) &&
               test_near(p.y, attempt.expected_y + delta.y) && test_near(v.x, expected.x) &&
               test_near(v.y, expected.y) && test_near(v.z, expected.z), attempt.name);
}

static void test_physics_gravity(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = 0;
    size_t a = 0;
    size_t b = 0;
    bool ready = scene_init(&scene) == SCENE_OK && physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &node, vec_zero())
              && test_physics_add(&world, &a, node, PHYSICS_SHAPE_SPHERE)
              && test_add_root(&scene, &node, vec_make(4, 0, 0))
              && test_physics_add(&world, &b, node, PHYSICS_SHAPE_SPHERE);
    if (!test_check(ready, "two gravity bodies"))
        return;
    world.bodies[a].motion.gravity_scale = 2;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               test_near(world.bodies[a].velocity_mps.y, 2 * world.bodies[b].velocity_mps.y),
               "gravity belongs to one body");
    float delta = world.bodies[b].velocity_mps.y;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               test_near(world.bodies[a].velocity_mps.y, 3 * delta),
               "one-step gravity request is consumed");
}

static void test_physics_stair(physics_shape_t shape, float height, bool ceiling)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t node = 0;
    size_t id = 0;
    size_t obstacle = 0;
    float half = height * PHYSICS_TEST_HALF;
    physics_desc_t box = {.shape = PHYSICS_SHAPE_AABB, .half_m = {1, half, 1}};
    vec3_t centre = vec_make(PHYSICS_TEST_STAIR_X_M, half, 0);
    bool ready = scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK
              && test_add_root(scene, &node, vec_make(0, PHYSICS_TEST_RADIUS_M, 0))
              && test_physics_add(world, &id, node, shape)
              && test_add_root(scene, &box.node, centre)
              && physics_add(world, &obstacle, box) == PHYSICS_OK;
    if (ready && ceiling) {
        box.half_m = vec_make(1, 0.1f, 1);
        ready = test_add_root(scene, &box.node, vec_make(0, 1.2f, 0))
             && physics_add(world, &obstacle, box) == PHYSICS_OK;
    }
    if (!test_check(ready, "stair setup"))
        return;
    physics_body_t *body = &world->bodies[id];
    body->velocity_mps = vec_make(3, 0, 2);
    body->on_ground = true;
    body->motion = (physics_motion_t){
        .step_height_m = PHYSICS_TEST_STEP_LIMIT_M, .follow_ground = true, .own_friction = true
    };
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK, "stair motion");
    vec3_t p = scene->nodes[node].position;
    test_check(test_near(p.z, 2 * PHYSICS_TEST_STEP_S) && test_near(body->velocity_mps.z, 2),
               "step rejection preserves movement along the side");
    if (height > PHYSICS_TEST_STEP_LIMIT_M || ceiling)
        test_check(test_near(p.y, 0.5f) && p.x < 0.01f && !body->on_ground,
                   "a high step or low ceiling blocks without granting support");
    else
        test_check(test_near(p.y, 0.7f) && p.x > 0.01f && body->on_ground, "climb low step");
}

static bool test_physics_add(physics_world_t *world, size_t *out_body, size_t node,
                             physics_shape_t shape)
{
    float half = PHYSICS_TEST_RADIUS_M;
    physics_desc_t desc = {
        .node = node,
        .shape = shape,
        .radius_m = shape == PHYSICS_SHAPE_SPHERE ? PHYSICS_TEST_RADIUS_M : 0.0f,
        .half_m = vec_make(half, half, half),
        .inverse_mass = 1.0f,
        .friction = PHYSICS_TEST_FRICTION
    };

    return physics_add(world, out_body, desc) == PHYSICS_OK;
}

static void test_physics_drop(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    terrain_t terrain = { .height_m = NULL };
    size_t node = 0;
    size_t body = 0;
    vec3_t position = vec_zero();
    bool grounded = false;
    bool stepped = true;

    bool built = scene_init(&scene) == SCENE_OK
              && physics_init(&world, &scene) == PHYSICS_OK
              && terrain_init_flat(&terrain, TERRAIN_MIN_GRID, PHYSICS_TEST_GROUND_CELL_M, 0.0f)
                 == TERRAIN_OK
              && test_add_root(&scene, &node, vec_make(0.0f, PHYSICS_TEST_DROP_Y, 0.0f))
              && test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE);
    if (!test_check(built, "drop setup")) {
        terrain_deinit(&terrain);
        return;
    }
    for (size_t step = 0; step < (size_t)PHYSICS_TEST_DROP_STEPS; step++)
        stepped = stepped && physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK;
    test_check(stepped, "drop steps");
    test_check(scene_position(&scene, &position, node) == SCENE_OK, "drop position");
    test_check(physics_grounded(&world, &grounded, body) == PHYSICS_OK && grounded,
               "dropped sphere is grounded");
    test_check(test_near(position.y, PHYSICS_TEST_RADIUS_M), "sphere rests on the surface");
    const physics_event_t *event = &world.report.events[0];
    test_check(world.report.count == 1 && !world.report.overflow &&
               event->kind == PHYSICS_CONTACT && event->a.slot == body &&
               nn_ref_is_none(event->b) && test_near_vec(event->normal, vec_up()) &&
               event->approach_mps >= 0 && event->approach_mps < PHYSICS_TEST_REST_MPS,
               "resting terrain approach is below 0.01 m/s");
    terrain_deinit(&terrain);
}

static void test_physics_diagonal(void)
{
    float heights[] = {1, 0, 0, 1};
    terrain_t terrain = { .height_m = heights, .grid = 2, .cell_m = 8 };
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t fixed = NN_NONE;
    size_t body = NN_NONE;
    vec3_t placed = vec_make(2, 0, 0);
    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_make(0, 0.5f, 0)) &&
                    test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE) &&
                    test_add_root(&scene, &fixed, placed), "terrain diagonal setup"))
        return;
    physics_desc_t box = { .node = fixed, .shape = PHYSICS_SHAPE_AABB,
                           .half_m = {0.5f, 0.5f, 0.5f}, .inverse_mass = 0 };
    if (!test_check(physics_add(&world, &body, box) == PHYSICS_OK &&
                    physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK,
                    "step on mesh diagonal"))
        return;
    test_check(test_near_vec(scene.nodes[node].position, vec_make(0, 1.5f, 0)),
               "sphere rests on mesh diagonal above the bilinear sample");
    test_check(test_near_vec(scene.nodes[fixed].position, placed), "embedded static box stays put");
}

static void test_physics_steep_approach(void)
{
    float heights[] = {
        -4.5f, -1.5f, 1.5f, 4.5f,
        -4.5f, -1.5f, 1.5f, 4.5f,
        -4.5f, -1.5f, 1.5f, 4.5f,
        -4.5f, -1.5f, 1.5f, 4.5f
    };
    terrain_t terrain = {
        .height_m = heights, .grid = PHYSICS_TEST_SLOPE_GRID, .cell_m = PHYSICS_TEST_SLOPE_CELL_M
    };
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t id = NN_NONE;
    vec3_t start = vec_make(0, PHYSICS_TEST_RADIUS_M, 0);
    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, start) &&
                    test_physics_add(&world, &id, node, PHYSICS_SHAPE_SPHERE), "steep approach"))
        return;
    physics_body_t *body = &world.bodies[id];
    body->velocity_mps = vec_make(3, 0, 2);
    body->on_ground = true;
    body->motion = (physics_motion_t){
        .walkable_y = PHYSICS_TEST_WALKABLE_Y, .follow_ground = true, .own_friction = true
    };
    test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               !body->on_ground && test_near_vec(body->velocity_mps, vec_make(0, 0, 2)),
               "steep contact preserves lateral speed without launching the walker");
}

static void test_physics_slope(void)
{
    /* The middle cell rises toward +X. The high left edge tips the smoothed normal
     * toward +X too, so following it would push the sphere into higher ground. */
    float heights[] = {
        6, 0, 2, 2,
        6, 0, 2, 2,
        6, 0, 2, 2,
        6, 0, 2, 2
    };
    terrain_t terrain = {
        .height_m = heights, .grid = PHYSICS_TEST_SLOPE_GRID, .cell_m = PHYSICS_TEST_SLOPE_CELL_M
    };
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    vec3_t position = vec_zero();
    bool grounded = false;
    float ground_m = 0;

    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_make(0, 1, 0)), "slope setup"))
        return;
    world.gravity_mps2 = vec_zero();
    physics_desc_t sphere = { .node = node, .shape = PHYSICS_SHAPE_SPHERE,
                              .radius_m = 1, .inverse_mass = 1 };
    if (!test_check(physics_add(&world, &body, sphere) == PHYSICS_OK &&
                    physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                    scene_position(&scene, &position, node) == SCENE_OK, "slope step"))
        return;
    test_check(physics_grounded(&world, &grounded, body) == PHYSICS_OK && grounded,
               "sphere is grounded on slope");
    test_check(test_near(position.x, 0) && test_near(position.z, 0),
               "terrain correction keeps the sphere over its original point");
    test_check(terrain_surface_height(&terrain, &ground_m, position.x, position.z) == TERRAIN_OK &&
               test_near(position.y - sphere.radius_m, ground_m),
               "sphere bottom meets the mesh at its final position");
    test_physics_slope_event(&world, &terrain);
}

static void test_physics_stack(void)
{
    float heights[] = {0, 0, 0, 0};
    terrain_t terrain = { .height_m = heights, .grid = 2, .cell_m = 8 };
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t lower = NN_NONE;
    size_t upper = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &lower, vec_make(0, 0.5f, 0)) &&
                    test_add_root(&scene, &upper, vec_make(0, 5, 0)) &&
                    test_physics_add(&world, &body, lower, PHYSICS_SHAPE_AABB) &&
                    test_physics_add(&world, &body, upper, PHYSICS_SHAPE_AABB), "stack setup"))
        return;
    for (size_t tick = 0; tick < PHYSICS_TEST_DROP_STEPS; tick++) {
        if (!test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                        test_near(scene.nodes[lower].position.y, 0.5f),
                        "lower box stays above ground throughout impact"))
            return;
    }
    test_check(test_near(scene.nodes[upper].position.y, 0.5f + PHYSICS_TEST_SEPARATION_M) &&
               world.bodies[body].on_ground, "upper box settles on the lower box");
}

static void test_physics_uphill(void)
{
    float heights[] = {0, 8, 0, 8};
    terrain_t terrain = { .height_m = heights, .grid = 2, .cell_m = 8 };
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t fixed = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_make(0, 4.5f, 0)) &&
                    test_physics_add(&world, &body, node, PHYSICS_SHAPE_AABB) &&
                    test_add_root(&scene, &fixed, vec_make(-0.5f, 4.5f, 0)), "uphill setup"))
        return;
    physics_desc_t box = { .node = fixed, .shape = PHYSICS_SHAPE_AABB,
                           .half_m = {0.5f, 0.5f, 0.5f}, .inverse_mass = 0 };
    if (!test_check(physics_add(&world, &body, box) == PHYSICS_OK &&
                    physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK,
                    "separate boxes uphill"))
        return;
    vec3_t position = scene.nodes[node].position;
    test_check(position.x > 0 && test_near(position.y, 4.5f + position.x),
               "sideways separation respects the new floor height");
    const physics_event_t *ground = &world.report.events[0];
    const physics_event_t *pair = &world.report.events[1];
    test_check(world.report.count == 2 && !world.report.overflow &&
               ground->kind == PHYSICS_CONTACT && nn_ref_is_none(ground->b) &&
               ground->normal.y > 0 && ground->approach_mps > 0 &&
               pair->kind == PHYSICS_CONTACT && pair->a.slot == ground->a.slot &&
               pair->b.slot == body, "repeated floor correction emits one ground and one pair");
}

static void test_physics_separate(physics_pair_t pair)
{
    scene_t scene;
    physics_world_t world;
    size_t node_a = 0;
    size_t node_b = 0;
    size_t body = 0;
    vec3_t pos_a = vec_zero();
    vec3_t pos_b = vec_zero();

    bool built = scene_init(&scene) == SCENE_OK
              && physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &node_a, vec_zero())
              && test_add_root(&scene, &node_b, vec_make(PHYSICS_TEST_PAIR_X, 0.0f, 0.0f))
              && test_physics_add(&world, &body, node_a, pair.shape_a)
              && test_physics_add(&world, &body, node_b, pair.shape_b);
    if (!test_check(built, pair.name))
        return;
    world.gravity_mps2 = vec_zero();
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK, pair.name);
    scene_position(&scene, &pos_a, node_a);
    scene_position(&scene, &pos_b, node_b);
    test_check(pos_b.x - pos_a.x >= PHYSICS_TEST_SEPARATION_M, pair.name);
}

static void test_physics_manual_box(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t box = NN_NONE;
    size_t sphere = NN_NONE;
    mat4_t local = mat_translate(vec_make(10, 0, 0));
    bool built = physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &box, vec_zero())
              && scene_set_local(&scene, box, local) == SCENE_OK
              && test_add_root(&scene, &sphere, vec_make(0.9f, 0, 0));
    if (!test_check(built, "manual box scene"))
        return;
    physics_desc_t obstacle = {
        .node = box, .shape = PHYSICS_SHAPE_AABB, .half_m = vec_make(1, 1, 1)
    };
    size_t body = NN_NONE;
    bool added = physics_add(&world, &body, obstacle) == PHYSICS_OK
              && test_physics_add(&world, &body, sphere, PHYSICS_SHAPE_SPHERE);
    if (!test_check(added, "box bodies"))
        return;
    world.gravity_mps2 = vec_zero();
    scene_update(&scene);
    physics_ray_t ray = { .delta = vec_make(12, 0, 0), .ignore_node = sphere };
    float fraction = 0;
    physics_status_t status = physics_cast_segment(&fraction, &world, ray);
    float face = fraction * ray.delta.x;
    if (!test_check(status == PHYSICS_OK && test_near(face, 9), "cast hits manual box at x=9"))
        return;
    vec3_t position = vec_zero();
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               scene_position(&scene, &position, sphere) == SCENE_OK && test_near(position.x, 0.9f),
               "no contact at the inactive TRS origin");
    test_check(scene_set_position(&scene, sphere, vec_make(face, 0, 0)) == SCENE_OK &&
               physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               scene_position(&scene, &position, sphere) == SCENE_OK &&
               test_near(face - position.x, 0.49f), "sphere separates at the hit face within slop");
}

static void test_physics_manual_motion(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    vec3_t start = vec_make(4, 5, 6);
    mat4_t local = mat_from_trs(start, vec_make(0, 1, 0), vec_make(2, 3, 4));
    bool built = physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &node, vec_up())
              && test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE)
              && physics_set_velocity(&world, body, vec_make(1, 1, -1)) == PHYSICS_OK
              && scene_set_local(&scene, node, local) == SCENE_OK;
    if (!test_check(built, "switch body to manual"))
        return;
    world.gravity_mps2 = vec_zero();
    bool stepped = physics_step(&world, NULL, 1) == PHYSICS_OK
                && physics_step(&world, NULL, 1) == PHYSICS_OK;
    if (!test_check(stepped, "step twice before scene update"))
        return;
    scene_update(&scene);
    mat4_t moved = scene.nodes[node].world;
    test_check(scene.nodes[node].pose == SCENE_POSE_MANUAL &&
               test_near_vec(mat_translation(moved), vec_make(6, 7, 4)),
               "manual motion accumulates");
    test_check(test_near_vec(mat_right(moved), mat_right(local)) &&
               test_near_vec(mat_up_axis(moved), mat_up_axis(local)) &&
               test_near_vec(mat_forward(moved), mat_forward(local)), "preserve manual basis");
    vec3_t position = vec_zero();
    test_check(scene_set_pose(&scene, node, SCENE_POSE_TRS) == SCENE_OK &&
               physics_step(&world, NULL, 1) == PHYSICS_OK &&
               scene_position(&scene, &position, node) == SCENE_OK &&
               test_near_vec(position, vec_make(1, 2, -1)), "resume from the stored TRS position");
}

static void test_physics_errors(void)
{
    scene_t scene;
    physics_world_t world;
    size_t root = 0;
    size_t child = 0;
    size_t body = 0;
    size_t added = 0;
    bool grounded = false;

    bool built = scene_init(&scene) == SCENE_OK
              && physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &root, vec_zero())
              && scene_add(&scene, &child, root) == SCENE_OK;
    if (!test_check(built, "physics error setup"))
        return;
    physics_desc_t vacant = { .node = scene.count };
    test_check(physics_add(&world, &body, vacant) == PHYSICS_ERR_SCENE, "reject vacant node");
    test_check(physics_init(NULL, &scene) == PHYSICS_ERR_ARG, "init null");
    test_check(physics_step(NULL, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_ERR_ARG, "step null");
    test_check(physics_grounded(&world, &grounded, 0) == PHYSICS_ERR_BOUNDS, "unknown body");
    test_check(physics_set_velocity(&world, 0, vec_zero()) == PHYSICS_ERR_BOUNDS,
               "velocity of unknown body");
    if (test_check(test_physics_add(&world, &body, child, PHYSICS_SHAPE_SPHERE), "child body"))
        test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_ERR_SCENE,
                   "a parented body cannot step");
    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK, "physics reinit"))
        return;
    for (size_t idx = 0; idx < (size_t)PHYSICS_MAX_BODIES; idx++) {
        if (test_physics_add(&world, &body, root, PHYSICS_SHAPE_SPHERE))
            added += 1;
    }
    test_check(added == (size_t)PHYSICS_MAX_BODIES, "world fills to capacity");
    test_check(!test_physics_add(&world, &body, root, PHYSICS_SHAPE_SPHERE), "world full");
    test_check(physics_remove(&world, 0) == PHYSICS_OK, "release first body");
    test_check(physics_remove(&world, 0) == PHYSICS_ERR_BOUNDS, "vacant body rejected");
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK, "skip vacant body");
    test_check(test_physics_add(&world, &body, root, PHYSICS_SHAPE_SPHERE) && body == 0,
               "reuse first body without moving other bodies");
}

static void test_physics_reference(void)
{
    physics_world_t world = {0};
    scene_t scene = {0};
    size_t node = NN_NONE;
    if (!test_check(scene_add(&scene, &node, NN_NONE) == SCENE_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK, "body reference setup"))
        return;
    physics_desc_t desc = { .node = node };
    size_t slot = NN_NONE;
    nn_ref_t ref = {0};
    size_t resolved = NN_NONE;
    test_check(physics_resolve_ref(&world, &resolved, ref) == PHYSICS_ERR_BOUNDS,
               "unissued reference is invalid");
    if (!test_check(physics_add(&world, &slot, desc) == PHYSICS_OK &&
                    physics_capture_ref(&world, &ref, slot) == PHYSICS_OK, "capture body"))
        return;
    test_check(physics_resolve_ref(&world, &resolved, ref) == PHYSICS_OK && resolved == slot,
               "resolve live body");
    nn_ref_t other = {0};
    test_check(scene_capture_ref(&scene, &other, node) == SCENE_OK, "capture matching node slot");
    test_check(physics_resolve_ref(&world, &resolved, other) == PHYSICS_ERR_STALE,
               "a node reference cannot resolve a body at the same index");
    resolved = NN_NONE;
    test_check(physics_remove(&world, slot) == PHYSICS_OK, "remove captured body");
    test_check(physics_resolve_ref(&world, &resolved, ref) == PHYSICS_ERR_STALE,
               "removed body is stale");
    test_check(physics_add(&world, &slot, desc) == PHYSICS_OK && slot == ref.slot,
               "reuse body slot");
    test_check(physics_resolve_ref(&world, &resolved, ref) == PHYSICS_ERR_STALE,
               "replacement rejects previous body");
    test_check(physics_capture_ref(&world, &ref, slot) == PHYSICS_OK, "capture replacement");
    test_check(physics_init(&world, &scene) == PHYSICS_OK, "reset graph");
    test_check(physics_add(&world, &slot, desc) == PHYSICS_OK, "add after reset");
    test_check(physics_resolve_ref(&world, &resolved, ref) == PHYSICS_ERR_STALE &&
               resolved == NN_NONE, "reset invalidates body without changing output");
}

static void test_physics_stale_node(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(scene_add(&scene, &node, NN_NONE) == SCENE_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK &&
                    test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE),
                    "body retains a node reference"))
        return;
    if (!test_check(scene_remove(&scene, node) == SCENE_OK &&
                    scene_add(&scene, &node, NN_NONE) == SCENE_OK, "replace collider node"))
        return;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_ERR_SCENE,
               "stale body cannot move the new node");
    float fraction = 1;
    physics_ray_t ray = { .ignore_node = NN_NONE };
    test_check(physics_cast_segment(&fraction, &world, ray) == PHYSICS_ERR_SCENE,
               "stale body cannot intersect the new node");
    physics_sphere_t sphere = {.ignore_node = NN_NONE};
    nn_ref_t ref = NN_REF_NONE;
    physics_overlaps_t result = {.bodies = &ref, .capacity = 1, .count = 9};
    test_check(physics_overlap_sphere(&result, &world, sphere) == PHYSICS_ERR_SCENE &&
               result.count == 9 && nn_ref_is_none(ref), "stale overlap leaves outputs alone");
}

static void test_physics_trigger_mesh(void)
{
    float heights[] = {1, 0, 0, 1};
    terrain_t terrain = {.height_m = heights, .grid = 2, .cell_m = PHYSICS_TEST_GROUND_CELL_M};
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t body = NN_NONE;
    physics_desc_t trigger = {.radius_m = PHYSICS_TEST_RADIUS_M, .trigger = true};
    vec3_t inside = vec_make(0, 1.25f, 0);
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &trigger.node, inside) &&
                    physics_add(world, &body, trigger) == PHYSICS_OK, "mesh trigger setup"))
        return;
    const physics_event_t *event = &world->report.events[0];
    test_check(physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN &&
               nn_ref_is_none(event->b) && !world->bodies[body].on_ground &&
               test_near_vec(scene->nodes[trigger.node].position, inside),
               "trigger above the bilinear surface enters the actual triangle without moving");
    test_check(physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 0, "terrain overlap produces no repeated begins");
    test_check(scene_set_position(scene, trigger.node, vec_make(0, 1.5f, 0)) == SCENE_OK &&
               physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_END,
               "tangency ends a terrain overlap");
    test_check(scene_set_position(scene, trigger.node, inside) == SCENE_OK &&
               physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN,
               "re-entering the terrain starts another overlap");
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_END,
               "removing terrain ends its overlap");
}

static void test_physics_steep(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    float heights[] = {0, 10, 20, 0, 10, 20, 0, 10, 20};
    terrain_t terrain = {.height_m = heights, .grid = 3, .cell_m = 1};
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &node, vec_make(0, 10.5f, 0)) &&
                    test_physics_add(world, &body, node, PHYSICS_SHAPE_SPHERE) &&
                    physics_set_velocity(world, body, vec_make(0, -PHYSICS_TEST_IMPACT_MPS, 0))
                    == PHYSICS_OK,
                    "steep terrain setup"))
        return;
    world->gravity_mps2 = vec_zero();
    const physics_event_t *event = &world->report.events[0];
    test_check(physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_CONTACT &&
               nn_ref_is_none(event->b) && test_near_vec(event->normal, vec_up()) &&
               test_near(event->approach_mps, 4) &&
               test_near(world->bodies[body].velocity_mps.y, 0),
               "steep terrain reports the vertical closing speed before correction");
}

static uint64_t test_physics_impact_hash(bool inspect)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t left = NN_NONE;
    size_t right = NN_NONE;
    size_t a = NN_NONE;
    size_t b = NN_NONE;
    float radius = PHYSICS_TEST_RADIUS_M;
    float speed = PHYSICS_TEST_IMPACT_MPS * PHYSICS_TEST_PAIR_SHARE;
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &left, vec_make(-radius, 0, 0)) &&
                    test_add_root(scene, &right, vec_make(radius, 0, 0)) &&
                    test_physics_add(world, &a, left, PHYSICS_SHAPE_SPHERE) &&
                    test_physics_add(world, &b, right, PHYSICS_SHAPE_SPHERE) &&
                    physics_set_velocity(world, a, vec_make(speed, 0, 0)) == PHYSICS_OK &&
                    physics_set_velocity(world, b, vec_make(-speed, 0, 0)) == PHYSICS_OK,
                    "closing pair setup"))
        return 0;
    world->gravity_mps2 = vec_zero();
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK, "impact");
    if (inspect) {
        const physics_event_t *event = &world->report.events[0];
        size_t slot = NN_NONE;
        test_check(world->report.count == 1 && event->kind == PHYSICS_CONTACT &&
                   test_near(event->approach_mps, 4) &&
                   test_near_vec(event->normal, vec_make(1, 0, 0)) &&
                   physics_resolve_ref(world, &slot, event->a) == PHYSICS_OK && slot == a &&
                   physics_resolve_ref(world, &slot, event->b) == PHYSICS_OK && slot == b,
                   "one impact at the initial 4 m/s closing speed");
    }
    uint64_t hash = 0;
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               replay_hash(world, &hash) == REPLAY_OK, "hash after impact");
    return hash;
}

static void test_physics_impact(void)
{
    uint64_t observed = test_physics_impact_hash(true);
    uint64_t ignored = test_physics_impact_hash(false);
    test_check(observed == ignored, "reading contacts leaves the simulation hash unchanged");
}

static void test_physics_crossing(size_t body, size_t sensor, size_t tick, vec3_t velocity)
{
    physics_world_t *world = &test_physics_report_world;
    size_t node = world->bodies[body].node.slot;
    float travel = velocity.x * PHYSICS_TEST_CROSS_STEP_S * (float)tick;
    float expected = PHYSICS_TEST_CROSS_START_M + travel;
    test_check(physics_step(world, NULL, PHYSICS_TEST_CROSS_STEP_S) == PHYSICS_OK &&
               test_near(test_physics_report_scene.nodes[node].position.x, expected) &&
               test_near_vec(world->bodies[body].velocity_mps, velocity),
               "trigger never imparts velocity or shifts the crossing body");
    if (tick != PHYSICS_TEST_CROSS_ENTER && tick != PHYSICS_TEST_CROSS_EXIT) {
        test_check(world->report.count == 0, "no repeats or zero-depth overlaps");
        return;
    }
    const physics_event_t *event = &world->report.events[0];
    bool entering = tick == PHYSICS_TEST_CROSS_ENTER;
    physics_event_kind_t kind = entering ? PHYSICS_TRIGGER_BEGIN : PHYSICS_TRIGGER_END;
    test_check(world->report.count == 1 && event->kind == kind &&
               event->a.slot == sensor && event->b.slot == body, "one trigger edge");
}

static void test_physics_trigger(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t node = NN_NONE;
    size_t box = NN_NONE;
    size_t body = NN_NONE;
    size_t sensor = NN_NONE;
    if (!test_check(scene_init(scene) == SCENE_OK &&
                    physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &node, vec_make(PHYSICS_TEST_CROSS_START_M, 0, 0)) &&
                    test_add_root(scene, &box, vec_zero()) &&
                    test_physics_add(world, &body, node, PHYSICS_SHAPE_SPHERE),
                    "crossing sphere setup"))
        return;
    physics_desc_t trigger = {.node = box, .shape = PHYSICS_SHAPE_AABB,
                              .half_m = {0.5f, 0.5f, 0.5f}, .trigger = true};
    if (!test_check(physics_add(world, &sensor, trigger) == PHYSICS_OK, "box trigger"))
        return;
    world->gravity_mps2 = vec_zero();
    vec3_t velocity = vec_make(PHYSICS_TEST_CROSS_MPS, 0, 0);
    test_check(physics_set_velocity(world, body, velocity) == PHYSICS_OK, "crossing speed");
    for (size_t i = 1; i <= PHYSICS_TEST_CROSS_STEPS; i++)
        test_physics_crossing(body, sensor, i, velocity);
    test_physics_trigger_reuse(body, node);
}

static void test_physics_trigger_reuse(size_t body, size_t node)
{
    physics_world_t *world = &test_physics_report_world;
    const physics_event_t *event = &world->report.events[0];
    if (!test_check(scene_set_position(&test_physics_report_scene, node, vec_zero()) == SCENE_OK &&
                    physics_set_velocity(world, body, vec_zero()) == PHYSICS_OK &&
                    physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                    world->report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN,
                    "re-entry"))
        return;
    nn_ref_t old = event->b;
    test_check(physics_remove(world, body) == PHYSICS_OK &&
               physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 0, "removal silently forgets a trigger overlap");
    size_t resolved = NN_NONE;
    test_check(test_physics_add(world, &body, node, PHYSICS_SHAPE_SPHERE) &&
               body == old.slot && physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN &&
               event->b.generation != old.generation &&
               physics_resolve_ref(world, &resolved, old) == PHYSICS_ERR_STALE,
               "new occupant starts its own overlap");
}

static void test_physics_trigger_roles(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t a = 0;
    size_t b = 0;
    physics_desc_t desc = {.radius_m = 0.5f};
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &desc.node, vec_zero()) &&
                    physics_add(world, &a, desc) == PHYSICS_OK &&
                    test_add_root(scene, &desc.node, vec_make(0.75f, 0, 0)) &&
                    physics_add(world, &b, desc) == PHYSICS_OK, "role switch setup"))
        return;
    const physics_event_t *event = world->report.events;
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_CONTACT, "solid pair");
    world->bodies[a].trigger = true;
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN,
               "a solid contact bit cannot hide the first begin");
    world->bodies[a].trigger = false;
    world->bodies[b].trigger = true;
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 0, "simultaneous trigger swap continues the overlap");
    world->bodies[a].trigger = true;
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 0, "lower trigger takes over without another begin");
    world->bodies[a].trigger = false;
    test_check(scene_set_position(scene, desc.node, vec_make(2, 0, 0)) == SCENE_OK &&
               physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_END &&
               event->a.slot == b && event->b.slot == a, "surviving trigger owns the end");
}

static void test_physics_trigger_stair(float height, bool moving_trigger)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    vec3_t start = vec_make(0, PHYSICS_TEST_RADIUS_M, 0);
    float half = height * PHYSICS_TEST_HALF;
    vec3_t center = vec_make(PHYSICS_TEST_STAIR_X_M, half, 0);
    physics_desc_t step = {
        .shape = PHYSICS_SHAPE_AABB, .half_m = {1, half, 1}, .trigger = !moving_trigger
    };
    size_t node = NN_NONE;
    size_t actor = NN_NONE;
    size_t stair = NN_NONE;
    bool ready = scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                 test_add_root(scene, &node, start) &&
                 test_physics_add(world, &actor, node, PHYSICS_SHAPE_AABB) &&
                 test_add_root(scene, &step.node, center) &&
                 physics_add(world, &stair, step) == PHYSICS_OK;
    if (!test_check(ready, "trigger stair setup"))
        return;
    world->gravity_mps2 = vec_zero();
    physics_body_t *body = &world->bodies[actor];
    body->trigger = moving_trigger;
    body->on_ground = true;
    body->motion = (physics_motion_t){
        .step_height_m = PHYSICS_TEST_STEP_LIMIT_M, .follow_ground = true, .own_friction = true
    };
    vec3_t velocity = vec_make(PHYSICS_TEST_CROSS_MPS, 0, 1);
    body->velocity_mps = velocity;
    vec3_t end = vec_add(start, vec_scale(velocity, PHYSICS_TEST_STEP_S));
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               test_near_vec(scene->nodes[node].position, end) && !body->on_ground &&
               test_near_vec(body->velocity_mps, velocity) && world->report.count == 1 &&
               world->report.events[0].kind == PHYSICS_TRIGGER_BEGIN,
               "a trigger crossing never steps up or loses sideways motion");
}

static void test_physics_trigger_ground(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    terrain_t terrain = {0};
    size_t node = 0;
    size_t body = 0;
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &node, vec_make(0, PHYSICS_TEST_RADIUS_M, 0)) &&
                    test_physics_add(world, &body, node, PHYSICS_SHAPE_SPHERE) &&
                    terrain_init_flat(&terrain, TERRAIN_MIN_GRID, 1, 0) == TERRAIN_OK,
                    "grounded sensor setup"))
        return;
    test_check(physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->bodies[body].on_ground, "rest on terrain before changing roles");
    world->bodies[body].trigger = true;
    test_check(physics_step(world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               !world->bodies[body].on_ground && world->bodies[body].velocity_mps.y < 0 &&
               world->report.count == 1 && world->report.events[0].kind == PHYSICS_TRIGGER_BEGIN &&
               nn_ref_is_none(world->report.events[0].b), "fall through terrain on the first tick");
    terrain_deinit(&terrain);
}

static void test_physics_overflow(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(scene_init(scene) == SCENE_OK &&
                    physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &node, vec_zero()), "dense trigger setup"))
        return;
    physics_desc_t desc = {.node = node, .radius_m = 1, .trigger = true};
    for (size_t i = 0; i < PHYSICS_MAX_BODIES; i++) {
        if (!test_check(physics_add(world, &body, desc) == PHYSICS_OK, "fill trigger table"))
            return;
    }
    size_t pairs = world->count * (world->count - 1) / 2;
    bool overflow = pairs > PHYSICS_MAX_EVENTS;
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.overflow == overflow &&
               world->report.count == (overflow ? PHYSICS_MAX_EVENTS : pairs),
               "one begin per trigger pair up to the reported capacity");
    test_check(physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 0 && !world->report.overflow,
               "overflow clears without repeating undisclosed overlaps");
    test_check(physics_remove(world, body) == PHYSICS_OK &&
               physics_add(world, &body, desc) == PHYSICS_OK &&
               physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == world->count - 1 && !world->report.overflow,
               "all references to the last slot are cleared on immediate reuse");
}

static void test_physics_queries(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t box = NN_NONE;
    size_t sphere = NN_NONE;
    size_t far_slot = NN_NONE;
    size_t near_slot = NN_NONE;
    if (!test_check(scene_init(scene) == SCENE_OK &&
                    physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &box, vec_make(5, 0, 0)) &&
                    test_add_root(scene, &sphere, vec_make(2, 0, 0)) &&
                    test_physics_add(world, &far_slot, box, PHYSICS_SHAPE_AABB) &&
                    test_physics_add(world, &near_slot, sphere, PHYSICS_SHAPE_SPHERE),
                    "query setup"))
        return;
    /* The cached TRS is only a decoy. The active transform is rotated and scaled. */
    mat4_t manual = mat_from_trs(vec_make(5, 0, 0), vec_up(), vec_make(3, 2, 1));
    test_check(scene_set_position(scene, box, vec_zero()) == SCENE_OK &&
               scene_set_local(scene, box, manual) == SCENE_OK, "manual query body");
    scene_update(scene);
    nn_ref_t old = test_physics_closest(sphere, far_slot, near_slot);
    test_physics_sphere_misses(box);
    test_physics_clearance(old);
    test_physics_endpoints(sphere, far_slot, near_slot);
    nn_ref_t overlap = test_physics_overlaps(box, far_slot, near_slot, old);
    size_t slot = NN_NONE;
    test_check(physics_remove(world, near_slot) == PHYSICS_OK &&
               test_physics_add(world, &near_slot, sphere, PHYSICS_SHAPE_SPHERE) &&
               physics_resolve_ref(world, &slot, old) == PHYSICS_ERR_STALE &&
               physics_resolve_ref(world, &slot, overlap) == PHYSICS_ERR_STALE,
               "both query results go stale on replacement");
}

static void test_physics_sphere_misses(size_t box)
{
    const physics_world_t *world = &test_physics_report_world;
    physics_segment_hit_t hit = {0};
    /* Both rays reach the sphere bounds check, which allows travel in either direction. */
    physics_ray_t ray = {.delta = {-2, 0, 0}, .ignore_node = box};
    physics_status_t status = physics_cast_segment_hit(&hit, world, ray);
    test_check(status == PHYSICS_OK && nn_ref_is_none(hit.body) && hit.fraction == 1,
               "moving away from a sphere misses");

    /* Follow a box edge outside the inscribed sphere. */
    ray.start.y = PHYSICS_TEST_RADIUS_M;
    ray.start.z = PHYSICS_TEST_RADIUS_M;
    ray.delta.x = 4;
    status = physics_cast_segment_hit(&hit, world, ray);
    test_check(status == PHYSICS_OK && nn_ref_is_none(hit.body) && hit.fraction == 1,
               "passing beside a sphere misses");
}

static void test_physics_clearance(nn_ref_t sphere)
{
    const physics_world_t *world = &test_physics_report_world;
    physics_ray_t ray = {.delta = {1, 0, 0}, .clearance_m = -1, .ignore_node = NN_NONE};
    physics_segment_hit_t hit = {.body = sphere, .fraction = PHYSICS_TEST_HALF};
    physics_status_t status = physics_cast_segment_hit(&hit, world, ray);
    test_check(status == PHYSICS_ERR_ARG && hit.body.slot == sphere.slot &&
               hit.body.generation == sphere.generation && hit.fraction == PHYSICS_TEST_HALF,
               "hit cast rejects negative clearance without changing the result");
    float fraction = PHYSICS_TEST_HALF;
    status = physics_cast_segment(&fraction, world, ray);
    test_check(status == PHYSICS_ERR_ARG && fraction == PHYSICS_TEST_HALF,
               "fraction cast rejects negative clearance without changing the result");
}

static void test_physics_count_probe(physics_sphere_t query)
{
    const physics_world_t *world = &test_physics_report_world;
    nn_ref_t guard = NN_REF_NONE;
    physics_overlaps_t hits = {.bodies = &guard, .capacity = 0};
    physics_status_t status = physics_overlap_sphere(&hits, world, query);
    if (!test_check(nn_ref_is_none(guard) && guard.generation == NN_REF_NONE.generation,
                    "zero capacity leaves the first overlap slot untouched"))
        return;
    test_check(status == PHYSICS_ERR_FULL && hits.count == 2,
               "zero capacity still counts both overlaps");
    hits = (physics_overlaps_t){0};
    status = physics_overlap_sphere(&hits, world, query);
    test_check(status == PHYSICS_ERR_FULL && hits.count == 2,
               "probe reports required overlap capacity");
}

static void test_physics_endpoints(size_t sphere, size_t far_slot, size_t near_slot)
{
    physics_world_t *world = &test_physics_report_world;
    physics_segment_hit_t hit = {0};
    physics_ray_t ray = {.ignore_node = sphere};
    ray.start.x = 6;
    ray.delta.x = -0.5f;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == far_slot && hit.fraction == 1 && hit.normal.x == 1,
               "the far endpoint counts, including reverse casts");
    ray.start.y = 1;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body) && hit.fraction == 1, "parallel miss differs from hit");
    ray = (physics_ray_t){.start = {2, 0, 0}, .ignore_node = NN_NONE};
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == near_slot && hit.fraction == 0 &&
               test_near_vec(hit.normal, vec_up()), "stationary start inside has a unit normal");
    ray = (physics_ray_t){.delta = {1, 0, 0}, .clearance_m = 0.5f, .ignore_node = NN_NONE};
    float fraction = 0;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               physics_cast_segment(&fraction, world, ray) == PHYSICS_OK &&
               hit.body.slot == near_slot && hit.fraction == 1 && fraction == hit.fraction,
               "both casts include clearance");
    ray.delta.x = NAN;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_ERR_ARG &&
               hit.body.slot == near_slot, "invalid cast leaves result alone");
}

static nn_ref_t test_physics_overlaps(size_t box, size_t far_slot, size_t near_slot, nn_ref_t old)
{
    physics_world_t *world = &test_physics_report_world;
    physics_sphere_t query = {.center = {3.5f, 0, 0}, .radius_m = 1, .ignore_node = NN_NONE};
    nn_ref_t refs[3] = {NN_REF_NONE, NN_REF_NONE, NN_REF_NONE};
    test_physics_count_probe(query);
    physics_overlaps_t hits = {.bodies = refs, .capacity = 1};
    test_check(physics_overlap_sphere(&hits, world, query) == PHYSICS_ERR_FULL &&
               hits.count == 2 && refs[0].slot == far_slot && nn_ref_is_none(refs[1]),
               "truncation leaves the next slot intact");
    hits.capacity = sizeof(refs) / sizeof(refs[0]);
    test_check(physics_overlap_sphere(&hits, world, query) == PHYSICS_OK &&
               hits.count == 2 && refs[0].slot == far_slot && refs[1].slot == near_slot &&
               refs[1].generation == old.generation, "touching both shapes counts as overlap");
    query.ignore_node = box;
    test_check(physics_overlap_sphere(&hits, world, query) == PHYSICS_OK &&
               hits.count == 1 && refs[0].slot == near_slot, "overlap skips the ignored node");
    query.ignore_node = NN_NONE;
    vec3_t corner = vec_make(4.875f, 1.375f, 0);
    test_check(scene_set_local(&test_physics_report_scene, box, mat_translate(corner)) == SCENE_OK,
               "move manual box into a corner case");
    scene_update(&test_physics_report_scene);
    test_check(physics_overlap_sphere(&hits, world, query) == PHYSICS_OK &&
               hits.count == 1 && refs[0].slot == near_slot, "an inflated box corner is not a hit");
    hits.bodies = NULL;
    test_check(physics_overlap_sphere(&hits, world, query) == PHYSICS_ERR_ARG &&
               physics_overlap_sphere(NULL, world, query) == PHYSICS_ERR_ARG,
               "nonzero output capacity requires storage and a count");
    hits.bodies = refs;
    query.radius_m = -1;
    test_check(physics_overlap_sphere(&hits, world, query) == PHYSICS_ERR_ARG &&
               hits.count == 1, "reject a negative radius");
    return refs[0];
}

static void test_physics_grazing_cast(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t box = NN_NONE;
    size_t sphere = NN_NONE;
    size_t first = NN_NONE;
    size_t second = NN_NONE;
    const float r = PHYSICS_TEST_RADIUS_M;
    if (!test_check(scene_init(scene) == SCENE_OK &&
                    physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &box, vec_make(r, r, 0)) &&
                    test_add_root(scene, &sphere, vec_zero()) &&
                    test_physics_add(world, &first, box, PHYSICS_SHAPE_AABB) &&
                    test_physics_add(world, &second, sphere, PHYSICS_SHAPE_SPHERE),
                    "grazing cast setup"))
        return;
    scene_update(scene);
    physics_segment_hit_t hit = {0};
    physics_ray_t ray = {
        .ignore_node = box, .start = {-PHYSICS_TEST_GRAZE_M, r, 0},
        .delta = {PHYSICS_TEST_GRAZE_M, 0, 0}
    };
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == second && hit.fraction == 1 && hit.point.x == 0 &&
               hit.normal.y == 1, "a tangent at the segment endpoint counts");
    ray.start.y = nextafterf(r, 1);
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body), "the adjacent parallel segment is still clear");
    ray.delta.y = r - ray.start.y;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == second && hit.fraction == 1,
               "a nearly parallel segment can reach the surface at its last point");
    test_physics_tie(first);
    test_physics_guard(box, sphere, second);
}

static void test_physics_guard(size_t box, size_t sphere, size_t second)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    float r = PHYSICS_TEST_RADIUS_M;
    physics_segment_hit_t hit = {0};
    physics_ray_t ray = {0};
    /* Each half-ulp addition alone rounds back to r. Together they reach the endpoint. */
    const float part = ldexpf(r, PHYSICS_TEST_HALF_ULP);
    mat4_t offset = mat_translate(vec_make(part + part, 0, 0));
    if (!test_check(scene_set_local(scene, sphere, offset) == SCENE_OK,
                    "offset the sphere by one double ulp"))
        return;
    scene_update(scene);
    ray = (physics_ray_t){.start = {-r, 0, 0}, .delta = {part, 0, 0},
                          .clearance_m = part, .ignore_node = box};
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == second && hit.fraction == 1,
               "rounding the travel bound cannot hide a closed endpoint");
}

static void test_physics_manual_trigger(void)
{
    scene_t *scene = &test_physics_report_scene;
    physics_world_t *world = &test_physics_report_world;
    size_t sensor = NN_NONE;
    size_t solid = NN_NONE;
    physics_desc_t desc = {.trigger = true, .radius_m = PHYSICS_TEST_RADIUS_M};
    vec3_t away = vec_make(5, 0, 0);
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    test_add_root(scene, &desc.node, away) &&
                    physics_add(world, &sensor, desc) == PHYSICS_OK, "manual trigger setup"))
        return;
    size_t node = desc.node;
    desc.trigger = false;
    if (!test_check(test_add_root(scene, &desc.node, vec_zero()) &&
                    physics_add(world, &solid, desc) == PHYSICS_OK, "manual trigger peer"))
        return;
    mat4_t moved = mat_from_trs(vec_zero(), vec_up(), vec_make(3, 2, 1));
    const physics_event_t *event = world->report.events;
    test_check(scene_set_local(scene, node, moved) == SCENE_OK &&
               physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN &&
               event->a.slot == sensor && event->b.slot == solid, "manual trigger enters");
    scene_update(scene);
    physics_ray_t ray = {.ignore_node = desc.node, .start = {-1, 0, 0}, .delta = {1, 0, 0}};
    physics_segment_hit_t hit = {0};
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == sensor && test_near(hit.fraction, 0.5f), "trigger is queryable");
    ray.ignore_triggers = true;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body), "optional trigger exclusion");
    test_check(scene_set_pose(scene, node, SCENE_POSE_TRS) == SCENE_OK &&
               physics_step(world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && event->kind == PHYSICS_TRIGGER_END,
               "restoring the parked TRS ends the overlap");
}

static nn_ref_t test_physics_closest(size_t sphere, size_t far_slot, size_t near_slot)
{
    physics_world_t *world = &test_physics_report_world;
    physics_ray_t ray = {.ignore_node = NN_NONE, .delta = {6, 0, 0}};
    physics_segment_hit_t hit = {0};
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == near_slot && test_near(hit.fraction, 0.25f) &&
               test_near_vec(hit.point, vec_make(1.5f, 0, 0)) &&
               test_near_vec(hit.normal, vec_make(-1, 0, 0)),
               "the closest body wins regardless of slot order");
    nn_ref_t old = hit.body;
    ray.ignore_node = sphere;
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == far_slot && test_near(hit.fraction, 0.75f) &&
               test_near_vec(hit.point, vec_make(4.5f, 0, 0)) &&
               test_near_vec(hit.normal, vec_make(-1, 0, 0)), "ignored sphere exposes box");
    return old;
}

static void test_physics_tie(size_t first)
{
    physics_world_t *world = &test_physics_report_world;
    float r = PHYSICS_TEST_RADIUS_M;
    physics_segment_hit_t hit = {0};
    physics_ray_t ray = {
        .ignore_node = NN_NONE, .start = {-PHYSICS_TEST_TIE_M, r, 0},
        .delta = {PHYSICS_TEST_TIE_M + PHYSICS_TEST_TIE_M, 0, 0}
    };
    test_check(physics_cast_segment_hit(&hit, world, ray) == PHYSICS_OK &&
               hit.body.slot == first && hit.fraction == 0.5f && hit.normal.x == -1,
               "the lower box slot wins an exact tie with a sphere tangent");
}

static void test_physics_slope_event(const physics_world_t *world, const terrain_t *terrain)
{
    vec3_t normal = vec_zero();
    const physics_event_t *contact = &world->report.events[0];
    test_check(terrain_normal(terrain, &normal, 0, 0) == TERRAIN_OK && normal.x > 0 &&
               world->report.count == 1 && contact->kind == PHYSICS_CONTACT &&
               nn_ref_is_none(contact->b) && test_near_vec(contact->normal, normal),
               "vertical separation reports the smoothed terrain response normal");
}

static void test_physics_rewind(void)
{
    physics_world_t *world = &test_physics_report_world;
    scene_t *scene = &test_physics_report_scene;
    physics_frame_t frames[PHYSICS_TEST_HISTORY] = {0};
    physics_history_t history = {0};
    physics_desc_t shape = { .radius_m = 1 };
    nn_ref_t old = NN_REF_NONE;
    nn_ref_t current = NN_REF_NONE;
    size_t body = NN_NONE;
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    physics_history_init(&history, frames, PHYSICS_TEST_HISTORY) == PHYSICS_OK &&
                    test_add_root(scene, &shape.node, vec_zero()) &&
                    physics_add(world, &body, shape) == PHYSICS_OK &&
                    physics_capture_ref(world, &old, body) == PHYSICS_OK, "rewind setup"))
        return;
    for (uint64_t i = 0; i < PHYSICS_TEST_RECORDS; ++i) {
        vec3_t center = vec_make(2 * ((float)i - 1), 0, 0);
        if (!test_check(scene_set_position(scene, shape.node, center) == SCENE_OK,
                        "move recorded collider"))
            return;
        scene_update(scene);
        test_check(physics_history_record(&history, world, PHYSICS_TEST_WRAP - 1 + i) == PHYSICS_OK,
                   "retain consecutive ticks through the short sequence wrap");
    }
    if (!test_check(physics_remove(world, body) == PHYSICS_OK &&
                    physics_add(world, &body, shape) == PHYSICS_OK &&
                    physics_capture_ref(world, &current, body) == PHYSICS_OK &&
                    current.slot == old.slot && current.generation != old.generation,
                    "replace the original collider"))
        return;
    uint64_t next = PHYSICS_TEST_WRAP + PHYSICS_TEST_HISTORY;
    test_check(scene_remove(scene, shape.node) == SCENE_OK &&
               physics_history_record(&history, world, next) == PHYSICS_ERR_SCENE &&
               history.tick == next - 1, "a stale recording never evicts retained poses");
    test_physics_past(&history, old, current);
}

static void test_physics_past(const physics_history_t *history, nn_ref_t old, nn_ref_t current)
{
    uint64_t latest = PHYSICS_TEST_WRAP + PHYSICS_TEST_HISTORY - 1;
    physics_rewind_t rewind = { .tick = latest, .ignore = current };
    physics_segment_hit_t hit = {0};
    physics_ray_t ray = {.start = {.z = 2}, .delta = {.z = -4}, .ignore_node = NN_NONE};
    test_check(physics_history_cast(history, &hit, &rewind, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body), "miss the current position");
    rewind.tick = 0;
    test_check(physics_history_cast(history, &hit, &rewind, ray) == PHYSICS_OK &&
               rewind.sampled == PHYSICS_TEST_WRAP && hit.body.generation == old.generation &&
               test_near(hit.fraction, 0.25f), "clamped query finds the original lifetime");
    physics_sphere_t ball = { .radius_m = 1, .ignore_node = NN_NONE };
    physics_overlaps_t rows = {0};
    test_check(physics_history_overlap_sphere(history, &rows, &rewind, ball) == PHYSICS_ERR_FULL &&
               rows.count == 1 && rewind.sampled == PHYSICS_TEST_WRAP,
               "measure historical overlap");
    rewind.ignore = old;
    test_check(physics_history_cast(history, &hit, &rewind, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body) &&
               physics_history_overlap_sphere(history, &rows, &rewind, ball) == PHYSICS_OK &&
               rows.count == 0, "only an exact original handle hides the recorded body");
    rewind.tick = latest + 1;
    hit.fraction = -1;
    test_check(physics_history_cast(history, &hit, &rewind, ray) == PHYSICS_ERR_ARG &&
               hit.fraction == -1 && rewind.sampled == PHYSICS_TEST_WRAP,
               "reject future ticks atomically");
}

static void test_physics_recorded_order(void)
{
    physics_world_t *world = &test_physics_report_world;
    scene_t *scene = &test_physics_report_scene;
    physics_frame_t frame = {0};
    physics_history_t history = {0};
    size_t first = NN_NONE;
    size_t second = NN_NONE;
    physics_desc_t sensor = {.trigger = true, .radius_m = 1};
    physics_desc_t wall = {.shape = PHYSICS_SHAPE_AABB, .half_m = {.x = 1, .y = 1, .z = 1}};
    if (!test_check(scene_init(scene) == SCENE_OK && physics_init(world, scene) == PHYSICS_OK &&
                    physics_history_init(&history, &frame, 1) == PHYSICS_OK &&
                    test_add_root(scene, &sensor.node, vec_zero()) &&
                    test_add_root(scene, &wall.node, vec_zero()) &&
                    physics_add(world, &first, sensor) == PHYSICS_OK &&
                    physics_add(world, &second, wall) == PHYSICS_OK, "tied history setup"))
        return;
    scene_update(scene);
    if (!test_check(physics_history_record(&history, world, 0) == PHYSICS_OK, "record the tie"))
        return;
    world->bodies[first].trigger = false;
    physics_rewind_t rewind = {.ignore = NN_REF_NONE};
    physics_segment_hit_t hit = {0};
    physics_ray_t ray = {.start = {.z = 2}, .delta = {.z = -1}, .ignore_node = NN_NONE};
    test_check(physics_history_cast(&history, &hit, &rewind, ray) == PHYSICS_OK &&
               hit.body.slot == first && hit.fraction == 1, "past endpoint tie uses lower slot");
    ray.ignore_triggers = true;
    test_check(physics_history_cast(&history, &hit, &rewind, ray) == PHYSICS_OK &&
               hit.body.slot == second, "past trigger exclusion uses recorded flags");
    physics_sphere_t ball = {.center = {.x = 2}, .radius_m = 1, .ignore_node = NN_NONE};
    nn_ref_t rows[] = {NN_REF_NONE, NN_REF_NONE};
    physics_overlaps_t results = {.bodies = rows, .capacity = 1};
    test_check(physics_history_overlap_sphere(&history, &results, &rewind, ball) ==
                   PHYSICS_ERR_FULL &&
               results.count == 2 && rows[0].slot == first && nn_ref_is_none(rows[1]),
               "truncated history includes the first tangent and preserves its next slot");
}
