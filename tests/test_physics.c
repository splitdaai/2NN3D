/* test_physics.c: terrain contact, pair separation, and physics error paths. */

#include <math.h>

#include "nn3d/replay.h"
#include "test.h"

enum {
    PHYSICS_TEST_DROP_STEPS = 180,
    PHYSICS_TEST_PAIRS = 3
};

static const float PHYSICS_TEST_STEP_S = 1.0f / 60.0f;
static const float PHYSICS_TEST_RADIUS_M = 0.5f;
static const float PHYSICS_TEST_DROP_Y = 3.0f;
static const float PHYSICS_TEST_PAIR_X = 0.6f;
static const float PHYSICS_TEST_SEPARATION_M = 0.99f;
static const float PHYSICS_TEST_FRICTION = 0.2f;
static const float PHYSICS_TEST_GROUND_CELL_M = 8.0f;
static const float PHYSICS_TEST_REST_MPS = 0.01f;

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

/* Adds a unit-mass body of one shape with the test radius or half extent. */
static bool test_physics_add(physics_world_t *world, size_t *out_body, size_t node,
                             physics_shape_t shape);

/* A sphere dropped on flat ground comes to rest on it. */
static void test_physics_drop(void);

/* The event reflects the direction of the impulse on very steep ground. */
static void test_physics_steep(void);

/* One overlapping pair ends a step apart. */
static void test_physics_separate(physics_pair_t pair);

/* Bad pointers, bad indices, a full world, and a parented body. */
static void test_physics_errors(void);

/* A retained body cannot resolve to a later occupant of the same slot. */
static void test_physics_reference(void);

/* A body cannot move or intersect a replacement for its original scene node. */
static void test_physics_stale_node(void);

/* The initial normal speed is recorded once even when several solver passes touch. */
static void test_physics_impact(void);

/* Trigger crossings do not alter motion. Removal forgets outstanding overlaps. */
static void test_physics_trigger(void);

/* Reusing a pair row for another role must preserve just the continuing overlaps. */
static void test_physics_trigger_roles(void);

/* Switching to a sensor over terrain releases ground support immediately. */
static void test_physics_trigger_ground(void);

/* Overflow is visible and does not lose the state of undisclosed overlaps. */
static void test_physics_overflow(void);

/* Segment hits report surface geometry. Overlap checks use the actual shapes. */
static void test_physics_queries(void);

/* A grazing cast must include the last point without changing exact slot ties. */
static void test_physics_grazing_cast(void);

void test_physics_run(void)
{
    test_physics_stale_node();
    test_physics_reference();
    test_physics_drop();
    test_physics_steep();
    test_physics_impact();
    test_physics_trigger();
    test_physics_trigger_roles();
    test_physics_trigger_ground();
    test_physics_overflow();
    test_physics_queries();
    test_physics_grazing_cast();
    for (size_t idx = 0; idx < (size_t)PHYSICS_TEST_PAIRS; idx++)
        test_physics_separate(PHYSICS_TEST_PAIR_CASES[idx]);
    test_physics_errors();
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
    scene_t scene;
    physics_world_t world;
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
    physics_desc_t trigger = {.node = node, .radius_m = 1, .trigger = true};
    if (test_check(physics_remove(&world, body) == PHYSICS_OK &&
                   physics_add(&world, &body, trigger) == PHYSICS_OK, "terrain trigger setup")) {
        test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                   world.report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN &&
                   nn_ref_is_none(event->b) && !world.bodies[body].on_ground &&
                   test_near(scene.nodes[node].position.y, position.y),
                   "a trigger inside terrain is neither grounded nor pushed");
        test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                   world.report.count == 0, "terrain overlap produces no repeated begins");
        test_check(scene_set_position(&scene, node, vec_make(0, 1, 0)) == SCENE_OK &&
                   physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                   world.report.count == 1 && event->kind == PHYSICS_TRIGGER_END,
                   "tangency ends a terrain overlap");
        test_check(scene_set_position(&scene, node, position) == SCENE_OK &&
                   physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                   world.report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN,
                   "re-entering the terrain starts another overlap");
        test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                   world.report.count == 1 && event->kind == PHYSICS_TRIGGER_END,
                   "removing terrain ends its overlap");
    }
    terrain_deinit(&terrain);
}

static void test_physics_steep(void)
{
    float heights[] = {0, 10, 20, 0, 10, 20, 0, 10, 20};
    terrain_t terrain = {.height_m = heights, .grid = 3, .cell_m = 1};
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    if (!test_check(physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_make(0, 10.5f, 0)) &&
                    test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE) &&
                    physics_set_velocity(&world, body, vec_make(0, -4, 0)) == PHYSICS_OK,
                    "steep terrain setup"))
        return;
    world.gravity_mps2 = vec_zero();
    const physics_event_t *event = &world.report.events[0];
    test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 1 && event->kind == PHYSICS_CONTACT &&
               nn_ref_is_none(event->b) && test_near_vec(event->normal, vec_up()) &&
               test_near(event->approach_mps, 4) && test_near(world.bodies[body].velocity_mps.y, 0),
               "steep terrain reports the vertical closing speed before correction");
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
    size_t count = 9;
    test_check(physics_overlap_sphere(&ref, 1, &count, &world, sphere) == PHYSICS_ERR_SCENE &&
               count == 9 && nn_ref_is_none(ref), "stale overlap leaves outputs alone");
}

static void test_physics_impact(void)
{
    static scene_t scene;
    static physics_world_t world;
    uint64_t hashes[2] = {0};
    for (size_t run = 0; run < 2; run++) {
        size_t left = NN_NONE, right = NN_NONE, a = NN_NONE, b = NN_NONE;
        if (!test_check(scene_init(&scene) == SCENE_OK &&
                        physics_init(&world, &scene) == PHYSICS_OK &&
                        test_add_root(&scene, &left, vec_make(-0.5f, 0, 0)) &&
                        test_add_root(&scene, &right, vec_make(0.5f, 0, 0)) &&
                        test_physics_add(&world, &a, left, PHYSICS_SHAPE_SPHERE) &&
                        test_physics_add(&world, &b, right, PHYSICS_SHAPE_SPHERE) &&
                        physics_set_velocity(&world, a, vec_make(2, 0, 0)) == PHYSICS_OK &&
                        physics_set_velocity(&world, b, vec_make(-2, 0, 0)) == PHYSICS_OK,
                        "closing pair setup"))
            return;
        world.gravity_mps2 = vec_zero();
        test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK, "impact");
        if (run == 0) {
            const physics_event_t *event = &world.report.events[0];
            size_t slot = NN_NONE;
            test_check(world.report.count == 1 && event->kind == PHYSICS_CONTACT &&
                       test_near(event->approach_mps, 4) &&
                       test_near_vec(event->normal, vec_make(1, 0, 0)) &&
                       physics_resolve_ref(&world, &slot, event->a) == PHYSICS_OK && slot == a &&
                       physics_resolve_ref(&world, &slot, event->b) == PHYSICS_OK && slot == b,
                       "one impact at the initial 4 m/s closing speed");
        }
        test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
                   replay_hash(&world, &hashes[run]) == REPLAY_OK, "hash after impact");
    }
    test_check(hashes[0] == hashes[1], "reading contacts leaves the simulation hash unchanged");
}

static void test_physics_trigger(void)
{
    static scene_t scene;
    static physics_world_t world;
    size_t node = NN_NONE, box = NN_NONE, body = NN_NONE, sensor = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_make(-2, 0, 0)) &&
                    test_add_root(&scene, &box, vec_zero()) &&
                    test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE),
                    "crossing sphere setup"))
        return;
    physics_desc_t trigger = {.node = box, .shape = PHYSICS_SHAPE_AABB,
                              .half_m = {0.5f, 0.5f, 0.5f}, .trigger = true};
    if (!test_check(physics_add(&world, &sensor, trigger) == PHYSICS_OK, "box trigger"))
        return;
    world.gravity_mps2 = vec_zero();
    vec3_t velocity = vec_make(2, 0, 0);
    physics_set_velocity(&world, body, velocity);
    const physics_event_t *event = &world.report.events[0];
    for (size_t i = 1; i <= 8; i++) {
        test_check(physics_step(&world, NULL, 0.25f) == PHYSICS_OK &&
                   test_near(scene.nodes[node].position.x, -2 + (float)i * 0.5f) &&
                   test_near_vec(world.bodies[body].velocity_mps, velocity),
                   "trigger never imparts velocity or shifts the crossing body");
        if (i == 3 || i == 6) {
            physics_event_kind_t kind = i == 3 ? PHYSICS_TRIGGER_BEGIN : PHYSICS_TRIGGER_END;
            test_check(world.report.count == 1 && event->kind == kind &&
                       event->a.slot == sensor && event->b.slot == body, "one trigger edge");
        } else {
            test_check(world.report.count == 0, "no repeats or zero-depth overlaps");
        }
    }
    scene_set_position(&scene, node, vec_zero());
    physics_set_velocity(&world, body, vec_zero());
    physics_step(&world, NULL, PHYSICS_TEST_STEP_S);
    test_check(world.report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN, "re-entry");
    nn_ref_t old = event->b;
    test_check(physics_remove(&world, body) == PHYSICS_OK &&
               physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 0, "removal silently forgets a trigger overlap");
    size_t resolved = NN_NONE;
    test_check(test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE) &&
               body == old.slot && physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN &&
               event->b.generation != old.generation &&
               physics_resolve_ref(&world, &resolved, old) == PHYSICS_ERR_STALE,
               "new occupant starts its own overlap");
}

static void test_physics_trigger_roles(void)
{
    static scene_t scene;
    static physics_world_t world;
    size_t a = 0, b = 0;
    physics_desc_t desc = {.radius_m = 0.5f};
    if (!test_check(scene_init(&scene) == SCENE_OK && physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &desc.node, vec_zero()) &&
                    physics_add(&world, &a, desc) == PHYSICS_OK &&
                    test_add_root(&scene, &desc.node, vec_make(0.75f, 0, 0)) &&
                    physics_add(&world, &b, desc) == PHYSICS_OK, "role switch setup"))
        return;
    const physics_event_t *event = world.report.events;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 1 && event->kind == PHYSICS_CONTACT, "solid pair");
    world.bodies[a].trigger = true;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 1 && event->kind == PHYSICS_TRIGGER_BEGIN,
               "a solid contact bit cannot hide the first begin");
    world.bodies[a].trigger = false;
    world.bodies[b].trigger = true;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 0, "simultaneous trigger swap continues the overlap");
    world.bodies[a].trigger = true;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 0, "lower trigger takes over without another begin");
    world.bodies[a].trigger = false;
    test_check(scene_set_position(&scene, desc.node, vec_make(2, 0, 0)) == SCENE_OK &&
               physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 1 && event->kind == PHYSICS_TRIGGER_END &&
               event->a.slot == b && event->b.slot == a, "surviving trigger owns the end");
}

static void test_physics_trigger_ground(void)
{
    static scene_t scene;
    static physics_world_t world;
    terrain_t terrain = {0};
    size_t node = 0, body = 0;
    if (!test_check(scene_init(&scene) == SCENE_OK && physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_make(0, PHYSICS_TEST_RADIUS_M, 0)) &&
                    test_physics_add(&world, &body, node, PHYSICS_SHAPE_SPHERE) &&
                    terrain_init_flat(&terrain, TERRAIN_MIN_GRID, 1, 0) == TERRAIN_OK,
                    "grounded sensor setup"))
        return;
    test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.bodies[body].on_ground, "rest on terrain before changing roles");
    world.bodies[body].trigger = true;
    test_check(physics_step(&world, &terrain, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               !world.bodies[body].on_ground && world.bodies[body].velocity_mps.y < 0 &&
               world.report.count == 1 && world.report.events[0].kind == PHYSICS_TRIGGER_BEGIN &&
               nn_ref_is_none(world.report.events[0].b), "fall through terrain on the first tick");
    terrain_deinit(&terrain);
}

static void test_physics_overflow(void)
{
    static scene_t scene;
    static physics_world_t world;
    size_t node = NN_NONE, body = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &node, vec_zero()), "dense trigger setup"))
        return;
    physics_desc_t desc = {.node = node, .radius_m = 1, .trigger = true};
    for (size_t i = 0; i < PHYSICS_MAX_BODIES; i++) {
        if (!test_check(physics_add(&world, &body, desc) == PHYSICS_OK, "fill trigger table"))
            return;
    }
    size_t pairs = world.count * (world.count - 1) / 2;
    bool overflow = pairs > PHYSICS_MAX_EVENTS;
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.overflow == overflow &&
               world.report.count == (overflow ? PHYSICS_MAX_EVENTS : pairs),
               "one begin per trigger pair up to the reported capacity");
    test_check(physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == 0 && !world.report.overflow,
               "overflow clears without repeating undisclosed overlaps");
    test_check(physics_remove(&world, body) == PHYSICS_OK &&
               physics_add(&world, &body, desc) == PHYSICS_OK &&
               physics_step(&world, NULL, PHYSICS_TEST_STEP_S) == PHYSICS_OK &&
               world.report.count == world.count - 1 && !world.report.overflow,
               "all references to the last slot are cleared on immediate reuse");
}

static void test_physics_queries(void)
{
    static scene_t scene;
    static physics_world_t world;
    size_t box = NN_NONE, sphere = NN_NONE;
    size_t far_slot = NN_NONE, near_slot = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &box, vec_make(5, 0, 0)) &&
                    test_add_root(&scene, &sphere, vec_make(2, 0, 0)) &&
                    test_physics_add(&world, &far_slot, box, PHYSICS_SHAPE_AABB) &&
                    test_physics_add(&world, &near_slot, sphere, PHYSICS_SHAPE_SPHERE),
                    "query setup"))
        return;
    scene_update(&scene);
    physics_ray_t ray = {.ignore_node = NN_NONE, .delta = {6, 0, 0}};
    physics_segment_hit_t hit = {0};
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == near_slot && test_near(hit.fraction, 0.25f) &&
               test_near_vec(hit.point, vec_make(1.5f, 0, 0)) &&
               test_near_vec(hit.normal, vec_make(-1, 0, 0)),
               "the closest body wins regardless of slot order");
    nn_ref_t old = hit.body;
    ray.ignore_node = sphere;
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == far_slot && test_near(hit.fraction, 0.75f) &&
               test_near_vec(hit.point, vec_make(4.5f, 0, 0)) &&
               test_near_vec(hit.normal, vec_make(-1, 0, 0)), "ignored sphere exposes box");
    ray.start.x = 6;
    ray.delta.x = -0.5f;
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == far_slot && hit.fraction == 1 && hit.normal.x == 1,
               "the far endpoint counts, including reverse casts");
    ray.start.y = 1;
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body) && hit.fraction == 1, "parallel miss differs from hit");
    ray = (physics_ray_t){.start = {2, 0, 0}, .ignore_node = NN_NONE};
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == near_slot && hit.fraction == 0 &&
               test_near_vec(hit.normal, vec_up()), "stationary start inside has a unit normal");
    ray = (physics_ray_t){.delta = {1, 0, 0}, .clearance_m = 0.5f, .ignore_node = NN_NONE};
    float fraction = 0;
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               physics_cast_segment(&fraction, &world, ray) == PHYSICS_OK &&
               hit.body.slot == near_slot && hit.fraction == 1 && fraction == hit.fraction,
               "both casts include clearance");
    ray.delta.x = NAN;
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_ERR_ARG &&
               hit.body.slot == near_slot, "invalid cast leaves result alone");

    physics_sphere_t query = {.center = {3.5f, 0, 0}, .radius_m = 1, .ignore_node = NN_NONE};
    nn_ref_t refs[3] = {NN_REF_NONE, NN_REF_NONE, NN_REF_NONE};
    size_t count = 0;
    test_check(physics_overlap_sphere(NULL, 0, &count, &world, query) == PHYSICS_ERR_FULL &&
               count == 2, "probe reports required overlap capacity");
    test_check(physics_overlap_sphere(refs, 1, &count, &world, query) == PHYSICS_ERR_FULL &&
               count == 2 && refs[0].slot == far_slot && nn_ref_is_none(refs[1]),
               "truncation leaves the next slot intact");
    test_check(physics_overlap_sphere(refs, 3, &count, &world, query) == PHYSICS_OK &&
               count == 2 && refs[0].slot == far_slot && refs[1].slot == near_slot &&
               refs[1].generation == old.generation, "touching both shapes counts as overlap");
    query.ignore_node = box;
    test_check(physics_overlap_sphere(refs, 3, &count, &world, query) == PHYSICS_OK &&
               count == 1 && refs[0].slot == near_slot, "overlap skips the ignored node");
    query.ignore_node = NN_NONE;
    scene_set_position(&scene, box, vec_make(4.875f, 1.375f, 0));
    scene_update(&scene);
    test_check(physics_overlap_sphere(refs, 3, &count, &world, query) == PHYSICS_OK &&
               count == 1 && refs[0].slot == near_slot, "an inflated box corner is not a hit");
    test_check(physics_overlap_sphere(NULL, 1, &count, &world, query) == PHYSICS_ERR_ARG &&
               physics_overlap_sphere(refs, 1, NULL, &world, query) == PHYSICS_ERR_ARG,
               "nonzero output capacity requires storage and a count");
    query.radius_m = -1;
    test_check(physics_overlap_sphere(refs, 3, &count, &world, query) == PHYSICS_ERR_ARG &&
               count == 1, "reject a negative radius");
    size_t slot;
    test_check(physics_remove(&world, near_slot) == PHYSICS_OK &&
               test_physics_add(&world, &near_slot, sphere, PHYSICS_SHAPE_SPHERE) &&
               physics_resolve_ref(&world, &slot, old) == PHYSICS_ERR_STALE &&
               physics_resolve_ref(&world, &slot, refs[0]) == PHYSICS_ERR_STALE,
               "both query results go stale on replacement");
}

static void test_physics_grazing_cast(void)
{
    static scene_t scene;
    static physics_world_t world;
    size_t box = NN_NONE, sphere = NN_NONE;
    size_t first = NN_NONE, second = NN_NONE;
    const float r = PHYSICS_TEST_RADIUS_M;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &box, vec_make(r, r, 0)) &&
                    test_add_root(&scene, &sphere, vec_zero()) &&
                    test_physics_add(&world, &first, box, PHYSICS_SHAPE_AABB) &&
                    test_physics_add(&world, &second, sphere, PHYSICS_SHAPE_SPHERE),
                    "grazing cast setup"))
        return;
    scene_update(&scene);
    physics_segment_hit_t hit;
    physics_ray_t ray = {.ignore_node = box, .start = {-0.01f, r, 0}, .delta = {0.01f, 0, 0}};
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == second && hit.fraction == 1 && hit.point.x == 0 &&
               hit.normal.y == 1, "a tangent at the segment endpoint counts");
    ray.start.y = nextafterf(r, 1);
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               nn_ref_is_none(hit.body), "the adjacent parallel segment is still clear");
    ray.delta.y = r - ray.start.y;
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == second && hit.fraction == 1,
               "a nearly parallel segment can reach the surface at its last point");
    ray = (physics_ray_t){.ignore_node = NN_NONE, .start = {-0.05f, r, 0}, .delta = {0.1f, 0, 0}};
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == first && hit.fraction == 0.5f && hit.normal.x == -1,
               "the lower box slot wins an exact tie with a sphere tangent");
    /* Each half-ulp addition alone rounds back to r. Together they reach the endpoint. */
    const float part = ldexpf(r, -53);
    mat4_t offset = mat_translate(vec_make(2 * part, 0, 0));
    if (!test_check(scene_set_local(&scene, sphere, offset) == SCENE_OK,
                    "offset the sphere by one double ulp"))
        return;
    scene_update(&scene);
    ray = (physics_ray_t){.start = {-r, 0, 0}, .delta = {part, 0, 0},
                          .clearance_m = part, .ignore_node = box};
    test_check(physics_cast_segment_hit(&hit, &world, ray) == PHYSICS_OK &&
               hit.body.slot == second && hit.fraction == 1,
               "rounding the travel bound cannot hide a closed endpoint");
}
