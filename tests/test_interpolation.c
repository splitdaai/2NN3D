/* test_interpolation.c: checks which poses a rendered frame may borrow from simulation. */

#include <math.h>

#include "test.h"

static const float INTERPOLATION_SPARE_X_M = 42.0f;
static const float INTERPOLATION_ROOT_X_M = 4.0f;
static const float INTERPOLATION_MIDPOINT = 0.5f;

/* Verifies midpoint and endpoints of fixed-step translation, scale and orientation. */
static void test_interpolation_poses(void);

/* Verifies that changes of parent, pose mode and slot identity discard stale history. */
static void test_interpolation_history(void);

/* Rejects invalid alpha and overlapping simulation and presentation graphs. */
static void test_interpolation_errors(void);

/* Equivalent quaternion signs produce the same orientation throughout the blend. */
static void test_interpolation_antipodes(void);

/* A pooled slot appears at its new position and resumes interpolation on its next step. */
static void test_interpolation_visibility(void);

/* Reusing a presentation graph retires holes and trimmed slots without copying spare capacity. */
static void test_interpolation_slots(void);

/* A trimmed tail stays untouched while old references retire inside the smaller view. */
static void test_interpolation_retirement(const scene_t *view, nn_ref_t removed,
                                          nn_ref_t trimmed, nn_ref_t live);

/* Newly inserted nodes occupy the old slots with fresh generations. */
static void test_interpolation_insertions(scene_t *view, nn_ref_t removed, nn_ref_t trimmed);

/* Compare each component with a general matrix product on a rotated, mirrored hierarchy. */
static void test_interpolation_matrices(void);

void test_interpolation_run(void)
{
    test_interpolation_poses();
    test_interpolation_history();
    test_interpolation_visibility();
    test_interpolation_slots();
    test_interpolation_matrices();
    test_interpolation_errors();
    test_interpolation_antipodes();
}

static void test_interpolation_poses(void)
{
    scene_t scene = {0};
    scene_t view = {0};
    size_t root = NN_NONE;
    size_t child = NN_NONE;
    bool added = test_add_root(&scene, &root, vec_zero());
    scene_status_t status = scene_add(&scene, &child, root);
    if (!test_check(added && status == SCENE_OK, "interpolation hierarchy"))
        return;
    scene_set_position(&scene, child, vec_make(0, 2, 0));
    scene_snapshot(&scene);
    scene_set_position(&scene, root, vec_make(4, 0, 0));
    scene_set_scale(&scene, root, vec_make(1, 3, 1));
    scene_set_rotation(&scene, root, (quat_t){ .imaginary = {0, 1, 0} });
    const float alphas[] = {0, 0.5f, 1};
    const vec3_t forwards[] = {{0, 0, -1}, {-1, 0, 0}, {0, 0, 1}};
    for (size_t i = 0; i < sizeof(alphas) / sizeof(alphas[0]); i++) {
        float t = alphas[i];
        status = scene_interpolate(&scene, &view, t);
        test_check(status == SCENE_OK, "presentation pose");
        vec3_t child_pos = mat_translation(view.nodes[child].world);
        test_check(test_near_vec(child_pos, vec_make(4 * t, 2 + 4 * t, 0)), "child inherits blend");
        test_check(test_near_vec(mat_forward(view.nodes[root].world), forwards[i]), "rotation arc");
    }
    test_check(scene.nodes[root].position.x == 4 && scene.nodes[root].previous.position.x == 0,
               "rendering preserves both simulation endpoints");
}

static void test_interpolation_history(void)
{
    scene_t scene = {0};
    scene_t view = {0};
    size_t root = NN_NONE;
    size_t child = NN_NONE;
    bool added = test_add_root(&scene, &root, vec_make(10, 0, 0));
    scene_status_t status = scene_add(&scene, &child, root);
    if (!test_check(added && status == SCENE_OK, "history hierarchy"))
        return;
    scene_snapshot(&scene);
    scene_set_position(&scene, child, vec_make(2, 0, 0));
    scene_set_parent(&scene, child, NN_NONE);
    scene_interpolate(&scene, &view, 0);
    test_check(mat_translation(view.nodes[child].world).x == 2, "reparent discards history");
    scene_snapshot(&scene);
    scene_set_local(&scene, child, mat_translate(vec_make(7, 0, 0)));
    scene_interpolate(&scene, &view, 0);
    test_check(mat_translation(view.nodes[child].world).x == 7, "manual matrix is immediate");
    scene_set_pose(&scene, child, SCENE_POSE_TRS);
    scene_set_position(&scene, child, vec_make(4, 0, 0));
    scene_interpolate(&scene, &view, 0);
    test_check(mat_translation(view.nodes[child].world).x == 4, "TRS starts with fresh history");
    scene_snapshot(&scene);
    scene_remove(&scene, child);
    size_t slot = NN_NONE;
    added = test_add_root(&scene, &slot, vec_make(9, 0, 0));
    if (!test_check(added && slot == child, "reused former child slot"))
        return;
    scene_interpolate(&scene, &view, 0);
    test_check(mat_translation(view.nodes[slot].world).x == 9, "new occupant has no history");
}

static void test_interpolation_slots(void)
{
    scene_t scene = {0};
    scene_t view = {0};
    size_t root = NN_NONE;
    size_t hole = NN_NONE;
    size_t child = NN_NONE;
    size_t tail = NN_NONE;
    nn_ref_t removed = {0};
    nn_ref_t trimmed = {0};
    nn_ref_t live = {0};
    if (!test_check(test_add_root(&scene, &root, vec_zero()) &&
                    test_add_root(&scene, &hole, vec_up()) &&
                    scene_add(&scene, &child, root) == SCENE_OK &&
                    test_add_root(&scene, &tail, vec_up()) &&
                    scene_capture_ref(&scene, &removed, hole) == SCENE_OK &&
                    scene_capture_ref(&scene, &trimmed, tail) == SCENE_OK &&
                    scene_capture_ref(&scene, &live, child) == SCENE_OK &&
                    scene_interpolate(&scene, &view, 0) == SCENE_OK, "fresh presentation graph"))
        return;
    /* The old tail marks the first slot beyond the new iteration limit. */
    vec3_t marker = vec_make(INTERPOLATION_SPARE_X_M, 0, 0);
    vec3_t offset = vec_make(INTERPOLATION_ROOT_X_M, 0, 0);
    if (!test_check(scene_set_position(&view, tail, marker) == SCENE_OK &&
                    scene_remove(&scene, hole) == SCENE_OK &&
                    scene_remove(&scene, tail) == SCENE_OK &&
                    scene_snapshot(&scene) == SCENE_OK &&
                    scene_set_position(&scene, root, offset) == SCENE_OK &&
                    scene_set_local(&scene, child, mat_translate(vec_up())) == SCENE_OK &&
                    scene_interpolate(&scene, &view, INTERPOLATION_MIDPOINT) == SCENE_OK,
                    "reuse smaller graph"))
        return;
    test_interpolation_retirement(&view, removed, trimmed, live);
    test_interpolation_insertions(&view, removed, trimmed);
    size_t slot = NN_NONE;
    test_check(scene_init(&scene) == SCENE_OK && scene_interpolate(&scene, &view, 1) == SCENE_OK &&
               view.count == 0 && scene_resolve_ref(&view, &slot, live) == SCENE_ERR_STALE,
               "empty source retires all presentation references");
}

static void test_interpolation_retirement(const scene_t *view, nn_ref_t removed,
                                          nn_ref_t trimmed, nn_ref_t live)
{
    size_t slot = NN_NONE;
    size_t tail = trimmed.slot;
    test_check(view->count == tail && view->nodes[tail].occupied &&
               view->nodes[tail].position.x == INTERPOLATION_SPARE_X_M, "spare storage untouched");
    test_check(scene_resolve_ref(view, &slot, removed) == SCENE_ERR_STALE &&
               scene_resolve_ref(view, &slot, trimmed) == SCENE_ERR_STALE, "discard old slots");
    test_check(scene_resolve_ref(view, &slot, live) == SCENE_OK && slot == live.slot &&
               !view->nodes[slot].visible && view->nodes[slot].pose == SCENE_POSE_MANUAL &&
               test_near_vec(mat_translation(view->nodes[slot].world), vec_make(2, 1, 0)),
               "hidden manual child inherits interpolated parent across a hole");
}

static void test_interpolation_insertions(scene_t *view, nn_ref_t removed, nn_ref_t trimmed)
{
    size_t slot = NN_NONE;
    test_check(scene_add(view, &slot, NN_NONE) == SCENE_OK && slot == removed.slot &&
               scene_add(view, &slot, NN_NONE) == SCENE_OK && slot == trimmed.slot &&
               test_near_vec(view->nodes[slot].position, vec_zero()) &&
               scene_resolve_ref(view, &slot, removed) == SCENE_ERR_STALE &&
               scene_resolve_ref(view, &slot, trimmed) == SCENE_ERR_STALE,
               "insertions initialize old slots with fresh generations");
}

static void test_interpolation_matrices(void)
{
    scene_t scene = {0};
    scene_t view = {0};
    const vec3_t positions[] = {{4, -1, 7}, {2, -3, 1}};
    size_t root = NN_NONE;
    size_t child = NN_NONE;
    if (!test_check(test_add_root(&scene, &root, positions[0]) &&
                    scene_add(&scene, &child, root) == SCENE_OK, "mirrored hierarchy"))
        return;
    const vec3_t angles[] = {{0.4f, -1.7f, 0.8f}, {-0.9f, 0.3f, 2.6f}};
    const vec3_t scales[] = {{2, -3, 0.4f}, {0.2f, 0.5f, -4}};
    if (!test_check(scene_set_position(&scene, child, positions[1]) == SCENE_OK &&
                    scene_snapshot(&scene) == SCENE_OK, "mirrored initial pose"))
        return;
    mat4_t expected = mat_identity();
    for (size_t i = 0; i < sizeof(angles) / sizeof(angles[0]); i++) {
        quat_t rotation = quat_from_euler(angles[i]);
        if (!test_check(scene_set_rotation(&scene, i, rotation) == SCENE_OK &&
                        scene_set_scale(&scene, i, scales[i]) == SCENE_OK, "mirrored local TRS"))
            return;
        expected = mat_mul(expected, mat_from_trs(positions[i], angles[i], scales[i]));
    }
    scene_update(&scene);
    if (!test_check(scene_interpolate(&scene, &view, 1) == SCENE_OK, "mirrored interpolation"))
        return;
    for (size_t i = 0; i < MAT_FLOATS; i++) {
        test_check(test_near(scene.nodes[child].world.m[i], expected.m[i]), "world TRS");
        test_check(test_near(view.nodes[child].world.m[i], expected.m[i]), "presented TRS");
    }
}

static void test_interpolation_errors(void)
{
    scene_t scene = {0};
    scene_t view = {0};
    const float invalid[] = {-0.1f, 1.1f, NAN};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        scene_status_t status = scene_interpolate(&scene, &view, invalid[i]);
        test_check(status == SCENE_ERR_ARG, "reject invalid alpha");
    }
    scene_status_t status = scene_interpolate(&scene, &scene, 0);
    test_check(status == SCENE_ERR_ARG, "reject aliased scene");
}

static void test_interpolation_antipodes(void)
{
    quat_t from = quat_from_euler(vec_make(0, 1, 0));
    quat_t to = { .imaginary = vec_scale(from.imaginary, -1), .w = -from.w };
    quat_t half = quat_nlerp(from, to, 0.5f);
    test_check(test_near_vec(mat_forward(quat_matrix(half)), mat_forward(quat_matrix(from))),
               "opposite quaternion signs do not cause a full turn");
    float squared = vec_dot(half.imaginary, half.imaginary) + half.w * half.w;
    test_check(test_near(squared, 1), "unit blend");
}

static void test_interpolation_visibility(void)
{
    scene_t scene = {0};
    scene_t view = {0};
    size_t slot = NN_NONE;
    bool added = test_add_root(&scene, &slot, vec_zero());
    if (!test_check(added, "pooled node"))
        return;
    scene_snapshot(&scene);
    scene_set_visible(&scene, slot, true);
    scene_set_position(&scene, slot, vec_make(10, 0, 0));
    scene_interpolate(&scene, &view, 0.5f);
    test_check(view.nodes[slot].visible && view.nodes[slot].position.x == 10, "new spawn is whole");
    scene_snapshot(&scene);
    scene_set_visible(&scene, slot, true);
    scene_set_position(&scene, slot, vec_make(12, 0, 0));
    scene_interpolate(&scene, &view, 0.5f);
    test_check(view.nodes[slot].position.x == 11, "continuously visible motion interpolates");
    scene_set_position_immediate(&scene, slot, vec_make(20, 0, 0));
    scene_set_rotation_immediate(&scene, slot, (quat_t){ .imaginary = {0, 1, 0} });
    scene_interpolate(&scene, &view, 0);
    test_check(view.nodes[slot].position.x == 20 && view.nodes[slot].rotation.imaginary.y == 1,
               "frame-driven position and quaternion are immediate");
}
