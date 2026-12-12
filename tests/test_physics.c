/* test_physics.c: terrain contact, pair separation, and physics error paths. */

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

/* The mesh diagonal supports dynamic bodies while an embedded static box stays put. */
static void test_physics_diagonal(void);

/* A falling box cannot drive the lower box into the floor, even on the impact tick. */
static void test_physics_stack(void);

/* A sideways separation onto higher ground must use the new horizontal position. */
static void test_physics_uphill(void);

/* One overlapping pair ends a step apart. */
static void test_physics_separate(physics_pair_t pair);

#if NN3D_PHYSICS_MAX_BODIES >= 25 && NN3D_SCENE_MAX_NODES >= 3
/* Resolves two spheres and a box with the box in the specified final slot. */
static bool test_physics_chain(vec3_t out[3], const float x[3], size_t last);

/* Later queries see displacements made earlier in the same pass. */
static void test_physics_blocks(void);
#endif

/* Bad pointers, bad indices, a full world, and a parented body. */
static void test_physics_errors(void);

/* A retained body cannot resolve to a later occupant of the same slot. */
static void test_physics_reference(void);

/* A body cannot move or intersect a replacement for its original scene node. */
static void test_physics_stale_node(void);

void test_physics_run(void)
{
    test_physics_stale_node();
    test_physics_reference();
    test_physics_drop();
    test_physics_diagonal();
    test_physics_stack();
    test_physics_uphill();
#if NN3D_PHYSICS_MAX_BODIES >= 25 && NN3D_SCENE_MAX_NODES >= 3
    test_physics_blocks();
#endif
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

#if NN3D_PHYSICS_MAX_BODIES >= 25 && NN3D_SCENE_MAX_NODES >= 3
static bool test_physics_chain(vec3_t out[3], const float x[3], size_t last)
{
    static scene_t scene;
    static physics_world_t world;
    if (scene_init(&scene) != SCENE_OK || physics_init(&world, &scene) != PHYSICS_OK)
        return false;
    world.gravity_mps2 = vec_zero();
    size_t nodes[3];
    for (size_t i = 0; i < 3; i++) {
        if (!test_add_root(&scene, &nodes[i], vec_make(x[i], 0, 0)))
            return false;
    }
    /* Remove the padding before stepping, leaving holes between the participants. */
    size_t body = NN_NONE;
    for (size_t i = 0; i < last; i++) {
        if (!test_physics_add(&world, &body, nodes[i == 0 ? 0 : 1], PHYSICS_SHAPE_SPHERE))
            return false;
    }
    if (!test_physics_add(&world, &body, nodes[2], PHYSICS_SHAPE_AABB) || body != last)
        return false;
    for (size_t i = 2; i < last; i++) {
        if (physics_remove(&world, i) != PHYSICS_OK)
            return false;
    }
    if (physics_step(&world, NULL, PHYSICS_TEST_STEP_S) != PHYSICS_OK)
        return false;
    for (size_t i = 0; i < 3; i++)
        out[i] = scene.nodes[nodes[i]].position;
    return true;
}

static void test_physics_blocks(void)
{
    /* Row one moves the first sphere towards the box. Row two moves the box towards the
     * second sphere. Both new contacts must be processed in the same pass. */
    const float cases[][3] = {{0.35f, 0, 1.6f}, {0, 1.6f, 0.35f}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        vec3_t compact[3];
        vec3_t sparse[3];
        if (!test_check(test_physics_chain(compact, cases[i], 2), "compact contact setup"))
            return;
        /* Force a new overlap across the bin edge at x=1, within and across mask words. */
        for (size_t last = 24; last <= 32 && last < PHYSICS_MAX_BODIES; last += 8) {
            if (!test_check(test_physics_chain(sparse, cases[i], last), "sparse contact setup"))
                return;
            test_check(sparse[i == 0 ? 2 : 1].x > 1.6f, "new contact reaches the far body");
            for (size_t j = 0; j < 3; j++)
                test_check(vec_near(compact[j], sparse[j], 0), "sparse solver order");
        }
    }
}
#endif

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
}
