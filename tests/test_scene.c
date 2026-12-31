/* test_scene.c: parent-before-child world matrices and scene error paths. */

#include <float.h>
#include <math.h>
#include <string.h>

#include "nn3d/reload.h"
#include "test.h"

static const float SCENE_QUARTER_TURN_RAD = 1.57079633f;

typedef struct {
    scene_material_t material;
    const char *label;
} scene_bad_material_t;

/* Verify work counts for a static forest, an edited leaf and propagated root motion. */
static void test_scene_changed(void);

/* Reparent and fill holes after deleting a dirty leaf. Compare with a full refresh. */
static void test_scene_changed_links(void);

/* Compare the displayed child with exhaustive interpolation of the same graph. */
static bool test_scene_view_matches(const scene_t *scene, scene_t *view, size_t child);

/* Reuse matrices only when neither interpolation nor an ancestor changes them. */
static void test_scene_changed_view(void);

/* Stay put on the cell boundary and shift both horizontal axes only on a crossing. */
static void test_scene_center(void);

/* Keep fixed-step endpoints, affine manual roots, descendants and identities aligned. */
static void test_scene_rebase(void);

/* An invalid late root must not move earlier roots, the origin or pending edits. */
static void test_scene_rebase_errors(void);

/* Bad live edits must not replace the material used by the current frame. */
static void test_scene_reload(void);

/* A child's world position is its parent's plus its own offset. */
static void test_scene_parenting(void);

/* Check a new node's default material and recovery from invalid assignments. */
static void test_scene_material(scene_t *scene, size_t first);

/* Invalid optical layers leave the borrowed scene's active material intact. */
static void test_scene_finish(scene_t *scene, size_t first);

/* Validate cell size and strength together, including disabled defaults. */
static void test_scene_grain(scene_t *scene, size_t node);

/* Bad arguments and bad links are reported, not applied. */
static void test_scene_errors(void);

/* Only a display graph gains the extra root, with a stable identity across frames. */
static void test_scene_presentation(void);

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

/* Check the wind parameters and the cached detail ladder against a valid baseline. */
static void test_scene_detail(void);

/* A cached ladder always needs a drawable fallback within its bounds. */
static void test_scene_coarse(scene_t *scene, size_t node, const scene_detail_t *detail);

/* Reject missing level and slot storage independently. */
static void test_scene_slots(scene_t *scene, size_t node, scene_detail_t detail);

void test_scene_run(void)
{
    test_scene_changed();
    test_scene_changed_links();
    test_scene_changed_view();
    test_scene_center();
    test_scene_rebase();
    test_scene_rebase_errors();
    test_scene_reload();
    test_scene_normal();
    test_scene_reference();
    test_scene_parenting();
    test_scene_errors();
    test_scene_rotation();
    test_scene_capacity();
    test_scene_presentation();
    test_scene_reuse();
    test_scene_detail();
}

static void test_scene_reload(void)
{
    scene_material_t material = {0};
    test_check(reload_material(&material, "1 2 3\r\n0 1 0\n2 0.5 0.75\n") == RELOAD_OK &&
               material.tint.z == 3 && material.emissive.y == 1 &&
               material.emissive_strength == 2 && material.metallic == 0.5f &&
               material.roughness == 0.75f,
               "material preview decodes RGBs and physical factors");
    const char *bad[] = {
        "", "2 0 0 0 0 0 0 0", "2 0 0 0 0 0 0 0 0 extra", "2+0 0 0 0 0 0 0 0",
        "2 0 0 0 0 0 0 0 nan", "2 0 0 0 0 0 0 -1 0", "2 0 0 1e38 0 0 10 1 1",
        "2 0 0 0 0 0 0 1 1.01", "2 1e100 0 0 0 0 0 1 1"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
        test_check(reload_material(&material, bad[i]) == RELOAD_ERR_MATERIAL &&
                   material.tint.z == 3 && material.roughness == 0.75f,
                   "invalid edit preserves the previous material");
}

static void test_scene_detail(void)
{
    scene_t scene;
    size_t node = 0;
    mesh_slot_t slots[2];
    mesh_cache_t cache = {0};
    scene_detail_t detail = {
        .count = 2, .cache = &cache, .radius_m = 1, .max_error_px = 1,
        .levels = {{.slot = 0, .error_m = 0.5f}, {.slot = 1, .error_m = 1}}
    };
    if (!test_check(scene_init(&scene) == SCENE_OK && test_add_root(&scene, &node, vec_zero()) &&
                    mesh_cache_init(&cache, slots, 2, 0) == MESH_OK, "detail test node"))
        return;
    test_scene_coarse(&scene, node, &detail);
    mesh_t point = {.vao = 1, .index_count = 3, .radius_m = 0};
    if (!test_check(scene_set_drawable(&scene, node, point, (texture_t){0}) == SCENE_OK &&
                    scene_set_detail(&scene, node, &detail) == SCENE_OK, "valid cached detail"))
        return;
    test_scene_slots(&scene, node, detail);
    scene_detail_t bad = detail;
    bad.wind_root_m = NAN;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "NaN wind root");
    bad = detail;
    bad.wind_response = NAN;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "NaN wind response");
    bad.wind_response = -1;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "negative wind response");
    bad = detail;
    bad.radius_m = 0;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "zero detail radius");
    bad.radius_m = INFINITY;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "infinite detail radius");
    bad = detail;
    bad.max_error_px = FLT_MAX;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "error threshold overflow");
    bad = detail;
    bad.levels[1].slot = bad.levels[0].slot;
    test_check(scene_set_detail(&scene, node, &bad) == SCENE_ERR_ARG, "repeated cache slot");
    test_check(scene.nodes[node].detail == &detail, "invalid ladder preserves previous detail");
}

static void test_scene_slots(scene_t *scene, size_t node, scene_detail_t detail)
{
    mesh_cache_t cache = *detail.cache;
    detail.cache = &cache;
    cache.slots = NULL;
    test_check(scene_set_detail(scene, node, &detail) == SCENE_ERR_ARG, "missing cache slots");
    mesh_slot_t slot = {0};
    cache.slots = &slot;
    cache.count = 0;
    detail.count = 1;
    test_check(scene_set_detail(scene, node, &detail) == SCENE_ERR_ARG, "empty cache table");
    cache.count = 1;
    detail.count = 0;
    test_check(scene_set_detail(scene, node, &detail) == SCENE_ERR_ARG, "empty cached ladder");
}

static void test_scene_coarse(scene_t *scene, size_t node, const scene_detail_t *detail)
{
    test_check(scene_set_detail(scene, node, detail) == SCENE_ERR_ARG, "drawable comes first");
    const struct {
        mesh_t mesh;
        const char *label;
    } cases[] = {
        {{.index_count = 3, .radius_m = 1}, "coarse mesh missing handle"},
        {{.vao = 1, .index_count = 0, .radius_m = 1}, "coarse mesh missing indices"},
        {{.vao = 1, .index_count = 3, .radius_m = NAN}, "coarse mesh NaN radius"},
        {{.vao = 1, .index_count = 3, .radius_m = -1}, "coarse mesh negative radius"},
        {{.vao = 1, .index_count = 3, .radius_m = 2}, "coarse mesh exceeds detail radius"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        test_check(scene_set_drawable(scene, node, cases[i].mesh, (texture_t){0}) == SCENE_OK &&
                   scene_set_detail(scene, node, detail) == SCENE_ERR_ARG &&
                   !scene->nodes[node].detail, cases[i].label);
    }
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

static void test_scene_material(scene_t *scene, size_t first)
{
    scene_material_t rough = scene->nodes[first].material;
    test_check(rough.ggx && rough.roughness == 1 && rough.metallic == 0 && rough.normal_scale == 1,
               "default is a rough GGX dielectric");
    test_check(rough.blend == SCENE_OPAQUE && rough.opacity == 0 && rough.cutoff == 0,
               "default surface is opaque with no blend or cutoff weight");
    static const scene_bad_material_t invalid[] = {
        {{.metallic = -1}, "negative metal"},
        {{.metallic = 2}, "excess metal"},
        {{.metallic = NAN}, "NaN metal"},
        {{.roughness = -1}, "negative roughness"},
        {{.roughness = 2}, "excess roughness"},
        {{.roughness = NAN}, "NaN roughness"},
        {{.tint.x = -1}, "negative tint"},
        {{.tint.y = NAN}, "NaN tint"},
        {{.tint.z = INFINITY}, "infinite tint"},
        {{.metallic_roughness = {.id = 1, .width_px = 1}}, "packed map missing height"},
        {{.normal_map = {.id = 1, .height_px = 1}}, "normal map missing width"},
        {{.normal_scale = NAN}, "NaN normal scale"},
        {{.occlusion_strength = -1}, "negative occlusion strength"},
        {{.occlusion_strength = 2}, "excess occlusion strength"},
        {{.occlusion_strength = NAN}, "NaN occlusion strength"},
        {{.emissive_map.id = 1}, "invalid emission map"},
        {{.emissive_strength = -1}, "negative emission strength"},
        {{.emissive.x = -1}, "negative emission colour"},
        {{.emissive_strength = FLT_MAX, .emissive.x = 2}, "emission x overflow"},
        {{.emissive_strength = FLT_MAX, .emissive.y = 2}, "emission y overflow"},
        {{.emissive_strength = FLT_MAX, .emissive.z = 2}, "emission z overflow"}
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        scene_status_t status = scene_set_material(scene, first, invalid[i].material);
        test_check(status == SCENE_ERR_ARG, invalid[i].label);
    }
    test_check(scene->nodes[first].material.roughness == 1 &&
               scene->nodes[first].material.emissive.y == 0, "bad factors leave material intact");
    test_scene_finish(scene, first);
}

static void test_scene_finish(scene_t *scene, size_t first)
{
    static const scene_bad_material_t invalid[] = {
        {{.clearcoat = -1}, "negative clearcoat"},
        {{.clearcoat = 2}, "excess clearcoat"},
        {{.clearcoat = NAN}, "NaN clearcoat"},
        {{.clearcoat_roughness = -1}, "negative coat roughness"},
        {{.clearcoat_roughness = 2}, "excess coat roughness"},
        {{.clearcoat_roughness = INFINITY}, "infinite coat roughness"},
        {{.transmission = -1}, "negative transmission"},
        {{.transmission = 2}, "excess transmission"},
        {{.transmission = NAN}, "NaN transmission"}
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        scene_status_t status = scene_set_material(scene, first, invalid[i].material);
        test_check(status == SCENE_ERR_ARG, invalid[i].label);
    }
    scene_material_t material = scene->nodes[first].material;
    test_check(material.clearcoat == 0 && material.clearcoat_roughness == 0 &&
               material.transmission == 0, "uncoated defaults survive invalid assignment");
}

static void test_scene_grain(scene_t *scene, size_t node)
{
    scene_material_t ground = scene->nodes[node].material;
    test_check(ground.grain.strength == 0, "grain defaults off");
    ground.grain = (scene_grain_t){.cell_m = 0.001f, .strength = 1};
    test_check(scene_set_material(scene, node, ground) == SCENE_OK, "minimum grain cell");
    static const scene_grain_t invalid[] = {
        {0, 1}, {0.0005f, 1}, {-1, 0}, {1025, 1}, {INFINITY, 1}, {NAN, 0},
        {1, -1}, {1, 2}, {1, NAN}
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        ground.grain = invalid[i];
        test_check(scene_set_material(scene, node, ground) == SCENE_ERR_ARG, "reject bad grain");
    }
    scene_grain_t saved = scene->nodes[node].material.grain;
    test_check(saved.cell_m == 0.001f && saved.strength == 1, "failed updates preserve grain");
    ground.grain = (scene_grain_t){.cell_m = 1024, .strength = 0};
    test_check(scene_set_material(scene, node, ground) == SCENE_OK, "retain size when disabled");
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
    test_scene_material(&scene, first);
    test_scene_grain(&scene, first);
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

static void test_scene_presentation(void)
{
    static scene_t scene;
    static scene_t view;
    nn_ref_t root = {0};
    vec3_t point = vec_make(1, 2, -3);
    vec3_t world;
    size_t slot = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &slot, vec_make(1, 0, 0)) &&
                    scene_interpolate(&scene, &view, 0) == SCENE_OK &&
                    scene_present_root(&view, &root, point) == SCENE_OK,
                    "append independent presentation root"))
        return;
    nn_ref_t first = root;
    test_check(scene.count == 1 && view.count == 2 && root.slot == 1 &&
               scene_resolve_ref(&scene, &slot, root) == SCENE_ERR_STALE &&
               scene_world_position(&view, &world, root.slot) == SCENE_OK &&
               test_near_vec(world, point), "presentation root is ready without a scene update");
    test_check(scene_present_root(&view, &root, point) == SCENE_ERR_ARG && view.count == 2,
               "cannot insert one presentation root twice");
    test_check(scene_interpolate(&scene, &view, 1) == SCENE_OK &&
               scene_resolve_ref(&view, &slot, first) == SCENE_ERR_STALE &&
               scene_present_root(&view, &root, vec_zero()) == SCENE_OK &&
               scene_resolve_ref(&view, &slot, first) == SCENE_OK && slot == root.slot,
               "a fresh display copy reuses the decoration identity");
    test_check(test_add_root(&scene, &slot, point) &&
               scene_interpolate(&scene, &view, 1) == SCENE_OK &&
               scene_present_root(&view, &root, point) == SCENE_OK &&
               root.generation != first.generation && root.slot == 2 &&
               scene_resolve_ref(&view, &slot, first) == SCENE_ERR_STALE,
               "a new simulation node displaces the decoration safely");
    test_check(scene_present_root(NULL, &root, point) == SCENE_ERR_ARG &&
               scene_present_root(&view, NULL, point) == SCENE_ERR_ARG && view.count == 3,
               "presentation requires a graph and a reference");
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
    nn_ref_t root = NN_REF_NONE;
    test_check(scene_present_root(&scene, &root, vec_zero()) == SCENE_ERR_FULL &&
               nn_ref_is_none(root) && scene.count == SCENE_MAX_NODES,
               "a full presentation preserves the reference and scene");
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

static void test_scene_changed(void)
{
    static scene_t scene;
    size_t root = NN_NONE;
    size_t branch = NN_NONE;
    size_t leaf = NN_NONE;
    size_t spare = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &root, vec_up()) &&
                    scene_add(&scene, &branch, root) == SCENE_OK &&
                    scene_add(&scene, &leaf, branch) == SCENE_OK, "tracked hierarchy"))
        return;
    while (scene.count < SCENE_MAX_NODES) {
        if (!test_check(test_add_root(&scene, &spare, vec_up()), "static root"))
            return;
    }
    test_check(scene_update_changed(&scene) == SCENE_MAX_NODES &&
               scene_update_changed(&scene) == 0, "clean scene has no transform work");
    scene_set_position(&scene, root, vec_up());
    scene_set_rotation(&scene, leaf, quat_identity());
    scene_set_visible(&scene, leaf, true);
    test_check(scene_update_changed(&scene) == 0, "same pose and visibility do no matrix work");
    scene_set_local(&scene, leaf, mat_translate(vec_make(1, 0, 0)));
    test_check(scene_update_changed(&scene) == 1, "single manual leaf rebuilt");
    scene_set_position(&scene, root, vec_make(2, 0, 0));
    scene_set_scale(&scene, branch, vec_make(3, 1, 1));
    test_check(scene_update_changed(&scene) == 3 &&
               mat_translation(scene.nodes[leaf].world).x == 5, "only moving subtree rebuilt");
    scene_set_pose(&scene, leaf, SCENE_POSE_TRS);
    test_check(scene_update_changed(&scene) == 1 &&
               mat_translation(scene.nodes[leaf].world).x == 2, "leave manual pose");
    scene.nodes[root].position.x = 7;
    scene_update(&scene);
    test_check(scene_update_changed(&scene) == 0 &&
               mat_translation(scene.nodes[leaf].world).x == 7, "raw edits refresh cache");
}

static void test_scene_changed_links(void)
{
    static scene_t scene;
    size_t a = NN_NONE;
    size_t b = NN_NONE;
    size_t child = NN_NONE;
    size_t leaf = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &a, vec_up()) &&
                    test_add_root(&scene, &b, vec_make(2, 0, 0)) &&
                    scene_add(&scene, &child, a) == SCENE_OK &&
                    scene_add(&scene, &leaf, child) == SCENE_OK, "editable hierarchy"))
        return;
    scene_update(&scene);
    if (!test_check(scene_set_parent(&scene, child, b) == SCENE_OK &&
                    scene_update_changed(&scene) == 2 &&
                    mat_translation(scene.nodes[leaf].world).x == 2 &&
                    scene_set_position(&scene, b, vec_make(3, 0, 0)) == SCENE_OK &&
                    scene_update_changed(&scene) == 3 &&
                    mat_translation(scene.nodes[leaf].world).x == 3,
                    "a clean subtree follows its new parent"))
        return;
    scene_set_position(&scene, a, vec_make(5, 0, 0));
    if (!test_check(scene_remove(&scene, a) == SCENE_OK && scene_update_changed(&scene) == 0,
                    "a removed root drops out of the pending work"))
        return;
    size_t replacement = NN_NONE;
    if (!test_check(test_add_root(&scene, &replacement, vec_up()) && replacement == a &&
                    scene_update_changed(&scene) == 1, "dirty replacement in first slot"))
        return;
    scene_set_parent(&scene, child, replacement);
    scene_set_position(&scene, replacement, vec_make(0, 0, 9));
    test_check(scene_update_changed(&scene) == 3, "replacement precedes its subtree");
    mat4_t incremental = scene.nodes[leaf].world;
    scene_update(&scene);
    test_check(!memcmp(&incremental, &scene.nodes[leaf].world, sizeof(incremental)),
               "tracked world matches exhaustive traversal");
}

static bool test_scene_view_matches(const scene_t *scene, scene_t *view, size_t child)
{
    static scene_t full;
    return scene_interpolate_changed(scene, view, 0.25f) == SCENE_OK &&
           scene_interpolate(scene, &full, 0.25f) == SCENE_OK &&
           !memcmp(&view->nodes[child].world, &full.nodes[child].world, sizeof(mat4_t)) &&
           scene_update_changed(view) == 0;
}

static void test_scene_changed_view(void)
{
    static scene_t scene;
    static scene_t view;
    size_t root = NN_NONE;
    size_t child = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &root, vec_up()) &&
                    scene_add(&scene, &child, root) == SCENE_OK, "interpolation hierarchy"))
        return;
    scene_set_position(&scene, child, vec_up());
    scene_snapshot(&scene);
    scene_set_position(&scene, root, vec_make(5, 10, 3));
    scene_set_euler(&scene, root, vec_make(0, SCENE_QUARTER_TURN_RAD, 0));
    for (size_t i = 0; i < 2; ++i) {
        if (i)
            scene_update_changed(&scene);
        test_check(test_scene_view_matches(&scene, &view, child),
                   "pending or clean inherited interpolation");
    }
    scene_snapshot(&scene);
    test_check(scene_set_rotation(&scene, root, quat_identity()) == SCENE_OK &&
               scene_update_changed(&scene) == 2 &&
               test_scene_view_matches(&scene, &view, child),
               "rotation alone changes both the simulation and interpolated subtree");
    scene_snapshot(&scene);
    test_check(scene_set_scale(&scene, root, vec_make(1, 3, 1)) == SCENE_OK &&
               scene_update_changed(&scene) == 2 &&
               test_scene_view_matches(&scene, &view, child),
               "scale alone changes the interpolated subtree");
    nn_ref_t decoration = NN_REF_NONE;
    if (!test_check(scene_present_root(&view, &decoration, vec_zero()) == SCENE_OK &&
                    scene_set_position(&view, decoration.slot, vec_up()) == SCENE_OK,
                    "tracked presentation root"))
        return;
    test_check(scene_update_changed(&view) == 1 &&
               mat_translation(view.nodes[decoration.slot].world).y == 1, "move decoration");
}

static void test_scene_center(void)
{
    static scene_t scene;
    const scene_point_t start = {8, 17, 0};
    vec3_t local = {0};
    size_t root = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK && scene_rebase(&scene, start) == SCENE_OK &&
                    test_add_root(&scene, &root, vec_up()), "horizontal grid"))
        return;
    scene_point_t point = {16, 20, -8};
    test_check(scene_center_xz(&scene, &local, point, 8) == SCENE_OK &&
               vec_near(local, vec_make(8, 3, -8), 0) && scene_update_changed(&scene) == 1,
               "boundary leaves the origin and pending transforms alone");
    point = (scene_point_t){14, 20, -12.25};
    test_check(scene_center_xz(&scene, &local, point, 8) == SCENE_OK &&
               vec_near(local, vec_make(-2, 3, 3.75f), 0) && scene.origin.y == 17 &&
               vec_near(mat_translation(scene.nodes[root].world), vec_make(-8, 1, 16), 0),
               "crossing Z snaps both horizontal axes and preserves altitude");
    point.x = 1e12 + 0.125;
    test_check(scene_center_xz(&scene, &local, point, 8) == SCENE_OK &&
               scene.origin.x == 1e12 && local.x == 0.125f,
               "crossing X computes a sub-metre offset before narrowing");
}

static void test_scene_rebase(void)
{
    static scene_t scene;
    static scene_t view;
    const scene_point_t far = {1e12, -1e12, 1e12};
    const scene_point_t point = {far.x + 0.125, far.y + 2, far.z - 1};
    vec3_t pos = {0};
    size_t root = NN_NONE;
    size_t child = NN_NONE;
    size_t manual = NN_NONE;
    nn_ref_t ref = NN_REF_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK && scene_rebase(&scene, far) == SCENE_OK &&
                    scene_to_local(&scene, &pos, point) == SCENE_OK && pos.x == 0.125f &&
                    test_add_root(&scene, &root, pos) &&
                    scene_add(&scene, &child, root) == SCENE_OK &&
                    scene_capture_ref(&scene, &ref, child) == SCENE_OK &&
                    test_add_root(&scene, &manual, vec_zero()), "large-world roots"))
        return;
    mat4_t basis = mat_replace_translation(mat_rotate_y(SCENE_QUARTER_TURN_RAD), pos);
    scene_set_local(&scene, manual, basis);
    scene_set_position(&scene, child, vec_up());
    scene_snapshot(&scene);
    scene_set_position(&scene, root, vec_make(2.125f, 2, -1));
    scene_point_t next = {far.x + 1, far.y + 2, far.z - 1};
    if (!test_check(scene_rebase(&scene, next) == SCENE_OK &&
                    scene_interpolate_changed(&scene, &view, 0.5f) == SCENE_OK &&
                    scene_resolve_ref(&view, &child, ref) == SCENE_OK, "rebased presentation"))
        return;
    scene_point_t actual = {0};
    pos = mat_translation(view.nodes[child].world);
    test_check(scene_to_absolute(&view, &actual, pos) == SCENE_OK &&
               actual.x == point.x + 1 && actual.y == point.y + 1 && actual.z == point.z,
               "absolute midpoint preserves child offset and both endpoints");
    mat4_t expected = mat_replace_translation(basis, vec_make(-0.875f, 0, 0));
    test_check(!memcmp(&scene.nodes[manual].world, &expected, sizeof(expected)) &&
               scene_update_changed(&scene) == 0, "manual root preserves basis");
}

static void test_scene_rebase_errors(void)
{
    static scene_t scene;
    static scene_t before;
    size_t root = NN_NONE;
    size_t last = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    test_add_root(&scene, &root, vec_up()) &&
                    test_add_root(&scene, &last, vec_make(FLT_MAX, 0, 0)), "overflow fixture"))
        return;
    before = scene;
    vec3_t out = vec_up();
    test_check(scene_rebase(&scene, (scene_point_t){.y = NAN}) == SCENE_ERR_ARG &&
               scene_rebase(&scene, (scene_point_t){.x = -FLT_MAX}) == SCENE_ERR_ARG &&
               !memcmp(&scene, &before, sizeof(scene)), "invalid origin and late overflow atomic");
    test_check(scene_to_local(&scene, &out, (scene_point_t){.y = DBL_MAX}) == SCENE_ERR_ARG &&
               scene_to_local(&scene, &out, (scene_point_t){.z = NAN}) == SCENE_ERR_ARG &&
               out.y == 1 && out.z == 0, "invalid absolute input preserves output");
    scene_point_t here = {0};
    scene_point_t target = {.x = -FLT_MAX};
    scene_point_t above = {8, DBL_MAX, 0};
    test_check(scene_center_xz(&scene, &out, here, 0) == SCENE_ERR_ARG &&
               scene_center_xz(&scene, &out, here, INFINITY) == SCENE_ERR_ARG &&
               scene_center_xz(&scene, &out, target, 1) == SCENE_ERR_ARG &&
               scene_center_xz(&scene, &out, above, 1) == SCENE_ERR_ARG &&
               vec_near(out, vec_up(), 0) && !memcmp(&scene, &before, sizeof(scene)),
               "invalid cell, rebase overflow and invalid height preserve output and scene");
    scene_set_local(&scene, last, (mat4_t){0});
    before = scene;
    test_check(scene_rebase(&scene, (scene_point_t){.y = 1}) == SCENE_ERR_ARG &&
               !memcmp(&scene, &before, sizeof(scene)), "projective manual root rejected");
}
