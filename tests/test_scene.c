/* test_scene.c: parent-before-child world matrices and scene error paths. */

#include <math.h>

#include "test.h"

static const float SCENE_QUARTER_TURN_RAD = 1.57079633f;

/* A child's world position is its parent's plus its own offset. */
static void test_scene_parenting(void);

/* Bad arguments and bad links are reported, not applied. */
static void test_scene_errors(void);

/* The graph refuses a node past its capacity. */
static void test_scene_capacity(void);

/* Rebuilds a graph using the same borrowed drawable handles. */
static void test_scene_reuse(void);

/* Checks unit conversion and that rejected rotations preserve the old orientation. */
static void test_scene_rotation(void);

/* A retained node cannot resolve to a later occupant of the same slot. */
static void test_scene_reference(void);

/* Normals follow rotations and use reciprocal scale. */
static void test_scene_normal(void);

void test_scene_run(void)
{
    test_scene_normal();
    test_scene_reference();
    test_scene_parenting();
    test_scene_errors();
    test_scene_rotation();
    test_scene_capacity();
    test_scene_reuse();
}

static void test_scene_normal(void)
{
    float normal[MAT_NORMAL_FLOATS] = {0};
    mat4_t rotation = mat_rotate_z(SCENE_QUARTER_TURN_RAD);
    mat4_t scale = mat_scale(vec_make(2.0f, 3.0f, 4.0f));
    mat4_t model = mat_mul(rotation, scale);
    if (!test_check(mat_normal(normal, MAT_NORMAL_FLOATS, model) == MAT_OK, "normal matrix"))
        return;
    vec3_t x = vec_make(normal[0], normal[1], normal[2]);
    vec3_t y = vec_make(normal[3], normal[4], normal[5]);
    test_check(test_near_vec(x, vec_make(0.0f, 0.5f, 0.0f)), "normal rotates positive X to Y");
    test_check(test_near_vec(y, vec_make(-1.0f / 3.0f, 0.0f, 0.0f)), "normal rotates Y to -X");
    vec3_t tangent = mat_mul_dir(model, vec_make(1.0f, -1.0f, 0.0f));
    test_check(test_near(vec_dot(vec_add(x, y), tangent), 0.0f), "normal stays perpendicular");
}

static void test_scene_parenting(void)
{
    scene_t scene;
    size_t root = 0;
    size_t child = 0;
    vec3_t world = vec_zero();

    if (!test_check(scene_init(&scene) == SCENE_OK, "scene init"))
        return;
    if (!test_check(test_add_root(&scene, &root, vec_make(1.0f, 2.0f, 3.0f)), "scene root"))
        return;
    if (!test_check(scene_add(&scene, &child, root) == SCENE_OK, "scene child"))
        return;
    test_check(scene_set_position(&scene, child, vec_make(4.0f, 0.0f, 0.0f)) == SCENE_OK,
               "child position");
    scene_update(&scene);
    test_check(scene_world_position(&scene, &world, child) == SCENE_OK, "child world");
    test_check(test_near_vec(world, vec_make(5.0f, 2.0f, 3.0f)), "child inherits parent");
}

static void test_scene_errors(void)
{
    scene_t scene;
    size_t first = 0;
    size_t second = 0;
    vec3_t out = vec_zero();

    if (!test_check(scene_init(&scene) == SCENE_OK, "scene init"))
        return;
    test_check(scene_init(NULL) == SCENE_ERR_ARG, "init null");
    test_check(scene_add(&scene, NULL, NN_NONE) == SCENE_ERR_ARG, "add null out");
    test_check(scene_add(&scene, &first, 0) == SCENE_ERR_PARENT, "parent must already exist");
    if (!test_check(scene_add(&scene, &first, NN_NONE) == SCENE_OK, "add first"))
        return;
    if (!test_check(scene_add(&scene, &second, NN_NONE) == SCENE_OK, "add second"))
        return;
    scene_material_t material = { .tint = {1, 0, 0}, .fog_per_m = 1 };
    test_check(scene_set_material(&scene, second, material) == SCENE_OK, "set material");
    test_check(scene.nodes[first].material.fog_per_m == 0, "neighbor keeps default material");
    test_check(test_near_vec(scene.nodes[first].material.tint, vec_make(1, 1, 1)),
               "default material leaves texture colours unchanged");
    material.fog_per_m = NAN;
    scene_status_t status = scene_set_material(&scene, second, material);
    test_check(status == SCENE_ERR_ARG, "reject non-finite fog density");
    material.fog_per_m = -1;
    test_check(scene_set_material(&scene, second, material) == SCENE_ERR_ARG,
               "reject negative fog");
    test_check(scene_set_parent(&scene, first, second) == SCENE_ERR_PARENT,
               "parent index must be lower");
    test_check(scene_set_position(&scene, scene.count, vec_zero()) == SCENE_ERR_BOUNDS,
               "position out of bounds");
    test_check(scene_position(&scene, NULL, first) == SCENE_ERR_ARG, "position null out");
    test_check(scene_world_position(NULL, &out, first) == SCENE_ERR_ARG, "world null scene");
}

static void test_scene_capacity(void)
{
    scene_t scene;
    size_t node = 0;
    size_t added = 0;

    if (!test_check(scene_init(&scene) == SCENE_OK, "scene init"))
        return;
    for (size_t idx = 0; idx < (size_t)SCENE_MAX_NODES; idx++) {
        if (scene_add(&scene, &node, NN_NONE) == SCENE_OK)
            added += 1;
    }
    test_check(added == (size_t)SCENE_MAX_NODES, "scene fills to capacity");
    test_check(scene_add(&scene, &node, NN_NONE) == SCENE_ERR_FULL, "scene full");
}

static void test_scene_reuse(void)
{
    scene_t scene = {0};
    size_t first = NN_NONE;
    size_t last = NN_NONE;
    mesh_t mesh = { .vao = 7 };
    texture_t texture = { .id = 8 };
    if (!test_check(scene_add(&scene, &first, NN_NONE) == SCENE_OK &&
                    scene_add(&scene, &last, first) == SCENE_OK, "reuse setup"))
        return;
    test_check(scene_remove(&scene, first) == SCENE_ERR_CHILDREN, "remove requires a leaf");
    test_check(scene_set_parent(&scene, last, NN_NONE) == SCENE_OK, "detach child");
    test_check(scene_set_drawable(&scene, first, mesh, texture) == SCENE_OK, "borrow handles");
    test_check(scene_remove(&scene, first) == SCENE_OK, "release interior slot");
    test_check(scene_remove(&scene, first) == SCENE_ERR_BOUNDS, "vacant slot rejected");
    size_t slot = NN_NONE;
    test_check(scene_add(&scene, &slot, NN_NONE) == SCENE_OK && slot == first, "reuse hole");
    test_check(!scene.nodes[slot].visible, "new node has no drawable");
    test_check(scene.nodes[slot].mesh.vao == 0 && scene.nodes[slot].texture.id == 0,
               "reused slot carries no stale drawable handles");
}

static void test_scene_rotation(void)
{
    scene_t scene = {0};
    size_t root = NN_NONE;
    scene_status_t status = scene_add(&scene, &root, NN_NONE);
    if (!test_check(status == SCENE_OK, "rotation node"))
        return;
    quat_t turn = { .imaginary = {0, 3, 0} };
    status = scene_set_rotation(&scene, root, turn);
    test_check(status == SCENE_OK && test_near(scene.nodes[root].rotation.imaginary.y, 1),
               "non-unit rotation normalized");
    const quat_t invalid[] = {{.w = 0}, {.w = NAN}, {.w = INFINITY}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        status = scene_set_rotation(&scene, root, invalid[i]);
        test_check(status == SCENE_ERR_ARG && scene.nodes[root].rotation.imaginary.y == 1,
                   "invalid magnitude preserves rotation");
    }
}

static void test_scene_reference(void)
{
    scene_t scene = {0};
    size_t slot = NN_NONE;
    nn_ref_t ref = {0};
    test_check(nn_ref_is_none(NN_REF_NONE), "absent reference has no slot");
    test_check(!nn_ref_is_none(ref), "slot zero is distinct from an absent reference");
    size_t resolved = NN_NONE;
    test_check(scene_resolve_ref(&scene, &resolved, ref) == SCENE_ERR_BOUNDS,
               "unissued reference is invalid");
    if (!test_check(scene_add(&scene, &slot, NN_NONE) == SCENE_OK &&
                    scene_capture_ref(&scene, &ref, slot) == SCENE_OK, "capture node"))
        return;
    test_check(scene_resolve_ref(&scene, &resolved, ref) == SCENE_OK && resolved == slot,
               "resolve live node");
    resolved = NN_NONE;
    test_check(scene_remove(&scene, slot) == SCENE_OK, "remove captured node");
    test_check(scene_resolve_ref(&scene, &resolved, ref) == SCENE_ERR_STALE,
               "removed node is stale");
    test_check(scene_add(&scene, &slot, NN_NONE) == SCENE_OK && slot == ref.slot,
               "reuse node slot");
    test_check(scene_resolve_ref(&scene, &resolved, ref) == SCENE_ERR_STALE,
               "replacement rejects previous node");
    test_check(scene_capture_ref(&scene, &ref, slot) == SCENE_OK, "capture replacement");
    test_check(scene_init(&scene) == SCENE_OK, "reset graph");
    test_check(scene_add(&scene, &slot, NN_NONE) == SCENE_OK, "add after reset");
    test_check(scene_resolve_ref(&scene, &resolved, ref) == SCENE_ERR_STALE &&
               resolved == NN_NONE, "reset invalidates node without changing output");
}
