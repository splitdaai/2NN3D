/* test_queue.c: the sort, culls and persistent LOD selection require no GL context. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/mesh_stream_internal.h"
#include "nn3d/draw_queue.h"
#include "nn3d/inspector.h"
#include "test.h"

/* Keep test-only scene storage off the 64 KiB WebAssembly stack. */
typedef struct {
    scene_t scene;
    draw_queue_t queue;
    draw_commands_t commands;
} test_queue_fixture_t;

static const scene_detail_t TEST_QUEUE_LEVELS = {
    .count = 2,
    .levels = {
        {.mesh = {.vao = 7, .index_count = 6, .radius_m = 1}, .below_px = 20},
        {.mesh = {.vao = 8, .index_count = 3, .radius_m = 1}, .below_px = 10}
    }
};

/* Check anchored rows at the frustum boundary and reject malformed offsets. */
static void test_queue_repeat(test_queue_fixture_t *fixture);

/* Apply the same row to a cache fallback and a single-joint pose. */
static void test_queue_repeat_bounds(test_queue_fixture_t *fixture, scene_repeat_t repeat);

/* Verify the selected triangle survives a mesh release without retaining a stale owner. */
static void test_queue_face(void);

/* Distinguish depth separation from containment, including the one-pixel safety margin. */
static void test_queue_separation(test_queue_fixture_t *fixture, draw_view_t view);

/* A triangle may remove only completely hidden colour draws from this view. */
static void test_queue_occlusion(test_queue_fixture_t *fixture);

/* A borrowed occluder can change visibility without edits to recorded draw inputs. */
static void test_queue_occlusion_commands(test_queue_fixture_t *fixture, draw_view_t view);

/* Move only the eye, then hide and restore the face with both meshes stationary. */
static void test_queue_occlusion_view(test_queue_fixture_t *fixture, draw_view_t view);

/* Recollect after an edit and inspect the second mesh without losing its shadow. */
static bool test_queue_mask(test_queue_fixture_t *fixture, draw_view_t view, bool expected);

/* Reset reusable caller storage before one queue scenario. */
static bool test_queue_reset(test_queue_fixture_t *fixture);

/* Verify that the camera, target and shader key participate in command reuse. */
static void test_queue_commands(test_queue_fixture_t *fixture);

/* A changed material, handle, visibility or world transform can affect any sorted entry. */
static void test_queue_changes(test_queue_fixture_t *fixture);

/* A recycled slot, dynamic draw, failure or intervening uncached pass ends the recording. */
static void test_queue_retire(test_queue_fixture_t *fixture);

/* Shrink the scene, then move the recording to another queue with a different view. */
static void test_queue_ownership(test_queue_fixture_t *fixture);

/* A valid animated draw must not leave its palette or posed bound in a rigid replay. */
static void test_queue_skin_commands(test_queue_fixture_t *fixture);

/* Check independent histories, caps, thresholds, viewport changes and single meshes. */
static void test_queue_presets(test_queue_fixture_t *fixture);

/* Load, miss and evict screen-error levels across two independent view histories. */
static void test_queue_cache(test_queue_fixture_t *fixture);

/* Preview the borrowed empty-cache fixture without changing its actual draw history. */
static void test_queue_cache_preview(const test_queue_fixture_t *fixture, draw_view_t view);

/* Compare a predicted view with the real draw without contaminating history. */
static void test_queue_preview(test_queue_fixture_t *fixture);

/* Check which requests block a hint for the borrowed fine-level preview. */
static void test_queue_hint_state(const test_queue_fixture_t *fixture,
                                  const scene_detail_t *detail, draw_view_t view);

/* Add competing hints to a borrowed two-slot cache with a capped node in slot one. */
static void test_queue_hint_priority(scene_t *scene, mesh_cache_t *cache, draw_view_t view);

/* Complete the resident ladder, compare both view histories and evict its two levels. */
static void test_queue_residents(test_queue_fixture_t *fixture, mesh_cache_t *cache,
                                 draw_view_t view);

/* Exercise both sources of the common bound and reject an oversized resident. */
static void test_queue_cache_bounds(test_queue_fixture_t *fixture);

/* Bracket the expected local pixel density with two narrow level transitions. */
static void test_queue_density(test_queue_fixture_t *fixture, vec3_t position, float scale,
                               float expected);

/* Check the anchored local plane and camera-independent motion in a reflected view. */
static void test_queue_wind(test_queue_fixture_t *fixture);

/* Compare wind directions and responses, including invalid slopes. */
static void test_queue_direction(test_queue_fixture_t *fixture, draw_view_t view, vec3_t bent);

/* Moving a root in either horizontal axis changes phase. A gust can enter the frustum. */
static void test_queue_phase(test_queue_fixture_t *fixture, draw_view_t view, vec3_t bent);

/* A gust must not move a stationary node across a detail or culling threshold. */
static void test_queue_wind_limits(test_queue_fixture_t *fixture);

/* Sample a full wind cycle, checking the requested level or an expected cull. */
static bool test_queue_cycle(test_queue_fixture_t *fixture, const scene_detail_t *detail,
                             size_t expected);

/* Compare a reflection with the direct view's tip, then advance and stop the wind. */
static void test_queue_reflection(test_queue_fixture_t *fixture, draw_view_t view, vec3_t bent);

/* Select the mesh of the required one-node fixture. Zero identifies a failed collection. */
static uint32_t test_queue_mesh(test_queue_fixture_t *fixture, draw_view_t view, float depth);

/* Supplies a camera with a focal length of 100 drawable pixels. */
static draw_view_t test_queue_view(void);

/* Adds an origin-centred test sphere at the specified positive camera depth. */
static bool test_queue_item(scene_t *scene, float depth, uint32_t texture, scene_blend_t blend);

/* Checks full-width object names, stable ties and the separate transparent key order. */
static void test_queue_sort(test_queue_fixture_t *fixture);

/* Check mesh grouping, equal-depth blends and a fully transparent surface. */
static void test_queue_ties(test_queue_fixture_t *fixture);

/* Verify invalid lens values leave the reusable queue empty. */
static void test_queue_lens(test_queue_fixture_t *fixture);

/* Exercise projected size and selection on a live one-node scene. */
static void test_queue_detail(test_queue_fixture_t *fixture);

/* Exercise both sides of the hysteresis band across successive collections. */
static void test_queue_hysteresis(test_queue_fixture_t *fixture, draw_view_t view);

/* Check when a returning mesh must use the nominal level inside the hysteresis band. */
static void test_queue_history(test_queue_fixture_t *fixture, draw_view_t view);

/* Verify culling thresholds on the required perspective fixture. */
static void test_queue_culls(test_queue_fixture_t *fixture, draw_view_t view);

/* The projected bound must include every mesh under scaled or sheared transforms. */
static void test_queue_bounds(test_queue_fixture_t *fixture, draw_view_t view);

/* A changed node, mesh or threshold must start from the nominal level. */
static void test_queue_reuse(test_queue_fixture_t *fixture, draw_view_t view);

/* Verify invalid detail tables leave the live node's borrowed table intact. */
static void test_queue_invalid_detail(scene_t *scene);

/* Check invalid culling limits and materials on a live node. */
static void test_queue_invalid_limits(scene_t *scene);

/* Fill the queue with colliding texture groups, check stable ties and verify invalidation. */
static void test_queue_full(test_queue_fixture_t *fixture);

/* An animated node entering the frustum must share its posed bound with the caster pass. */
static void test_queue_pose(test_queue_fixture_t *fixture);

/* The pose can cross a screen threshold. Every selectable mesh needs a compatible palette. */
static void test_queue_pose_levels(test_queue_fixture_t *fixture, size_t slot, draw_view_t view);

/* Tests the intersection of the colour and shadow lists. */
static void test_queue_shadows(test_queue_fixture_t *fixture);

/* Inspect a live child at reduced detail across a hidden sibling and a vacant slot. */
static void test_queue_inspector(test_queue_fixture_t *fixture);

/* Reuse the selected child's index. A stale generation starts a fresh inspection. */
static void test_queue_reselect(test_queue_fixture_t *fixture, inspector_t *sample);

void test_queue_run(void)
{
    test_queue_fixture_t *fixture = calloc(1, sizeof(*fixture));
    if (!test_check(fixture != NULL, "allocate queue test scene"))
        return;
    test_queue_commands(fixture);
    test_queue_changes(fixture);
    test_queue_retire(fixture);
    test_queue_ownership(fixture);
    test_queue_skin_commands(fixture);
    test_queue_sort(fixture);
    test_queue_ties(fixture);
    test_queue_lens(fixture);
    test_queue_full(fixture);
    test_queue_detail(fixture);
    test_queue_presets(fixture);
    test_queue_cache(fixture);
    test_queue_preview(fixture);
    test_queue_cache_bounds(fixture);
    /* At 4 m near depth and 3 m radial extent the perspective multiplier is 5/4. */
    test_queue_density(fixture, vec_make(1.2f, 1.6f, -5), 1, 31.25f);
    test_queue_density(fixture, vec_make(0, 0, -7), 3, 93.75f);
    test_queue_repeat(fixture);
    test_queue_wind(fixture);
    test_queue_wind_limits(fixture);
    test_queue_shadows(fixture);
    test_queue_face();
    test_queue_occlusion(fixture);
    test_queue_pose(fixture);
    test_queue_inspector(fixture);
    free(fixture);
}

static bool test_queue_reset(test_queue_fixture_t *fixture)
{
    assert(fixture != NULL);
    memset(&fixture->queue, 0, sizeof(fixture->queue));
    memset(&fixture->commands, 0, sizeof(fixture->commands));
    scene_status_t status = scene_init(&fixture->scene);
    return test_check(status == SCENE_OK, "reset live scene");
}

static draw_view_t test_queue_view(void)
{
    draw_view_t view = {.view = mat_identity(), .height_px = 200, .program = UINT32_MAX};
    mat_perspective_t lens = {.fov_y_rad = 1.57079633f, .aspect = 1, .near_m = 0.1f,
                              .far_m = 100};
    test_check(mat_perspective(&view.projection, lens) == MAT_OK, "queue projection");
    return view;
}

static bool test_queue_item(scene_t *scene, float depth, uint32_t texture, scene_blend_t blend)
{
    assert(scene != NULL);
    assert(depth > 0);
    mesh_t mesh = {.vao = UINT32_MAX, .index_count = 6, .radius_m = 1};
    scene_material_t material = {.blend = blend, .opacity = 0.5f};
    size_t node = NN_NONE;
    return test_add_root(scene, &node, vec_make(0, 0, -depth)) &&
           scene_set_drawable(scene, node, mesh, (texture_t){.id = texture}) == SCENE_OK &&
           scene_set_material(scene, node, material) == SCENE_OK;
}

static void test_queue_commands(test_queue_fixture_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    view.commands = &fixture->commands;
    if (!test_queue_reset(fixture) ||
        !test_check(test_queue_item(scene, 5, 1, SCENE_OPAQUE), "command setup"))
        return;
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               !view.commands->replays, "first frame compiles the visible draw");
    mat4_t expected = mat_mul(mat_mul(view.projection, view.view), scene->nodes[0].world);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && view.commands->replays == 1 &&
               !memcmp(&view.commands->clips[0], &expected, sizeof(expected)),
               "unchanged frame replays the exact clip transform");
    view.view.m[12] = 12;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && !queue->count,
               "camera movement drops an offscreen object");
    view.shadows = true;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               !queue->entries[0].visible && queue->entries[0].caster,
               "shadow pass restores an offscreen caster");
    view.projection.m[0] *= 0.1f;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->entries[0].visible,
               "wider projection restores colour");
    view.program = 3;
    test_check(draw_collect(queue, scene, view) == DRAW_OK &&
               queue->entries[0].key.layer_program == 3, "new shader changes the sort key");
    view.height_px = 600;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && view.commands->replays == 1 &&
               draw_collect(queue, scene, view) == DRAW_OK && view.commands->replays == 2,
               "viewport change compiles once");
}

static void test_queue_changes(test_queue_fixture_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    view.commands = &fixture->commands;
    if (!test_queue_reset(fixture) ||
        !test_check(test_queue_item(scene, 5, 1, SCENE_OPAQUE) &&
                    test_queue_item(scene, 120, 1, SCENE_OPAQUE), "command edit setup"))
        return;
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1,
               "record an offscreen slot too");
    test_check(scene_set_position(scene, 1, vec_make(0, 0, -3)) == SCENE_OK, "move into view");
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 2 &&
               queue->entries[0].node == 1, "movement changes culling and depth order");
    scene_material_t blend = {.blend = SCENE_BLENDED, .opacity = 0.5f};
    test_check(scene_set_material(scene, 1, blend) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && queue->entries[1].node == 1,
               "transparency changes submission order");
    mesh_t mesh = scene->nodes[0].mesh;
    mesh.index_count = 3;
    test_check(scene_set_drawable(scene, 0, mesh, scene->nodes[0].texture) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK &&
               queue->entries[0].mesh.index_count == 3,
               "geometry changes even when the VAO does not");
    test_check(scene_set_drawable(scene, 0, mesh, (texture_t){.id = 7}) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && !view.commands->replays,
               "texture changes rebuild the batch");
    test_check(scene_set_visible(scene, 0, false) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].node == 1, "hidden slot leaves the batch");
}

static void test_queue_retire(test_queue_fixture_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    view.commands = &fixture->commands;
    nn_ref_t ref = {0};
    if (!test_queue_reset(fixture) ||
        !test_check(test_queue_item(scene, 5, 1, SCENE_OPAQUE) &&
                    scene_capture_ref(scene, &ref, 0) == SCENE_OK, "slot lifetime setup"))
        return;
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK &&
               scene_remove(scene, 0) == SCENE_OK && test_queue_item(scene, 5, 1, SCENE_OPAQUE),
               "replace a slot with an identical drawable");
    scene_update(scene);
    size_t slot = NN_NONE;
    test_check(scene_resolve_ref(scene, &slot, ref) != SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && !view.commands->replays,
               "a stale generation cannot replay");
    draw_view_t other = test_queue_view();
    other.view.m[12] = 20;
    test_check(draw_collect(queue, scene, other) == DRAW_OK && !queue->count &&
               draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1,
               "an uncached pass replaces the recorded queue");
    view.skin_count = 1;
    test_check(draw_collect(queue, scene, view) == DRAW_ERR_ARG && !queue->count,
               "invalid skin input must not be hidden by replay");
    view.skin_count = 0;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               !view.commands->replays, "recover after an invalid pass");
    test_check(scene_set_detail(scene, 0, &TEST_QUEUE_LEVELS) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && !view.commands->replays,
               "detail selection stays live on every pass");
}

static void test_queue_ownership(test_queue_fixture_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    view.commands = &fixture->commands;
    if (!test_queue_reset(fixture) ||
        !test_check(test_queue_item(scene, 5, 1, SCENE_OPAQUE) &&
                    test_queue_item(scene, 6, 1, SCENE_OPAQUE), "two visible drawables"))
        return;
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 2,
               "record both slots before removing the last");
    test_check(scene_remove(scene, 1) == SCENE_OK, "remove the last drawable");
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].node == 0, "a shorter scene drops the removed command");
    draw_queue_t *other = calloc(1, sizeof(*other));
    if (!test_check(other != NULL, "allocate second draw queue"))
        return;
    view.view.m[12] = 20;
    test_check(draw_collect(other, scene, view) == DRAW_OK && !other->count,
               "record the empty view on a second queue");
    test_check(draw_collect(queue, scene, view) == DRAW_OK && !queue->count,
               "the first queue cannot replay commands owned by the second");
    free(other);
}

static void test_queue_skin_commands(test_queue_fixture_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    size_t slot = NN_NONE;
    mesh_t mesh = {.vao = 1, .index_count = 6, .radius_m = 1, .skin_vbo = 2, .joint_count = 1};
    mat4_t scale = mat_scale(vec_make(7, 7, 7));
    draw_skin_t skin = {.matrices = &scale, .count = 1};
    if (!test_queue_reset(fixture) ||
        !test_check(test_add_root(scene, &slot, vec_make(0, 0, -10)) &&
                    scene_set_drawable(scene, slot, mesh, (texture_t){.id = 1}) == SCENE_OK &&
                    scene_capture_ref(scene, &skin.node, slot) == SCENE_OK, "skin command setup"))
        return;
    scene_update(scene);
    draw_view_t view = test_queue_view();
    view.commands = &fixture->commands;
    view.skins = &skin;
    view.skin_count = 1;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].radius_m == 7 && queue->skin_by_slot[slot] == 1,
               "the palette scales the animated bound");
    view.skins = NULL;
    view.skin_count = 0;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].radius_m == 1 && queue->skin_by_slot[slot] == 0,
               "dropping the palette restores the rigid bound and clears the skin slot");
}

static void test_queue_repeat(test_queue_fixture_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    if (!test_queue_reset(fixture) || !test_queue_item(scene, 4, 1, SCENE_OPAQUE))
        return;
    test_check(scene_set_position(scene, 0, vec_make(13, 0, -4)) == SCENE_OK, "place anchor");
    scene_update(scene);
    scene_detail_t row = {.repeat = {.step_m = {-3, 0, 0}, .excursion_m = {-2, 0, 0}}};
    test_check(scene_set_detail(scene, 0, &row) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && !queue->count,
               "disabled repeats leave the anchor outside");
    row.repeat.count = 1;
    test_check(scene_set_detail(scene, 0, &row) == SCENE_ERR_ARG, "reject a single-copy row");
    row.repeat.count = 3;
    test_check(scene_set_detail(scene, 0, &row) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].visible && queue->entries[0].radius_m == 9,
               "include the last copy and its full excursion in one bound");
    row.repeat.stride_rad = INFINITY;
    test_check(scene_set_detail(scene, 0, &row) == SCENE_ERR_ARG, "reject infinite row stride");
    row.repeat.stride_rad = 0;
    row.repeat.speed_rad_s = NAN;
    test_check(scene_set_detail(scene, 0, &row) == SCENE_ERR_ARG &&
               draw_collect(queue, scene, view) == DRAW_ERR_ARG, "reject invalid row motion");
    row.repeat.speed_rad_s = 1;
    row.repeat.count = SCENE_MAX_REPEATS + 1;
    test_check(scene_set_detail(scene, 0, &row) == SCENE_ERR_ARG, "bound instance count");
    row.repeat.count = 3;
    row.repeat.step_m.y = FLT_MAX;
    test_check(scene_set_detail(scene, 0, &row) == SCENE_ERR_ARG, "reject overflowed extent");
    row.repeat.step_m.y = 0;
    scene_material_t blend = {.blend = SCENE_BLENDED, .opacity = 0.5f};
    test_check(scene_set_material(scene, 0, blend) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_ERR_ARG, "no unsorted alpha rows");
    test_check(scene_set_detail(scene, 0, NULL) == SCENE_OK, "release row");
    test_queue_repeat_bounds(fixture, row.repeat);
}

static void test_queue_repeat_bounds(test_queue_fixture_t *fixture, scene_repeat_t repeat)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    mesh_slot_t slot;
    mesh_cache_t cache;
    scene_detail_t cached = {
        .repeat = repeat, .cache = &cache, .radius_m = 1.5f, .max_error_px = 1,
        .count = 1, .levels = {{.slot = 0, .error_m = 1}}
    };
    if (!test_queue_reset(fixture) ||
        !test_check(test_queue_item(scene, 4, 1, SCENE_OPAQUE) &&
                    mesh_cache_init(&cache, &slot, 1, 0) == MESH_OK, "set up row bounds"))
        return;
    scene_update(scene);
    test_check(scene_set_detail(scene, 0, &cached) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].radius_m == 9.5f, "add row extent to the empty cache bound");
    mat4_t joint = mat_translate(vec_make(4, 0, 0));
    draw_skin_t skin = {.matrices = &joint, .count = 1};
    view.skins = &skin;
    view.skin_count = 1;
    mesh_t mesh = scene->nodes[0].mesh;
    mesh.skin_vbo = 2;
    mesh.joint_count = 1;
    scene_detail_t row = {.repeat = repeat};
    test_check(scene_set_drawable(scene, 0, mesh, (texture_t){.id = 1}) == SCENE_OK &&
               scene_set_detail(scene, 0, &row) == SCENE_OK &&
               scene_capture_ref(scene, &skin.node, 0) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].radius_m == 13, "add row extent to the posed mesh bound");
    mesh.radius_m = FLT_MAX;
    joint = mat_scale(vec_make(2, 1, 1));
    test_check(scene_set_drawable(scene, 0, mesh, (texture_t){.id = 1}) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_ERR_ARG, "reject overflowed row bound");
    test_check(scene_set_detail(scene, 0, NULL) == SCENE_OK, "release repeated bounds");
}

static void test_queue_sort(test_queue_fixture_t *fixture)
{
    assert(fixture != NULL);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    if (!test_check(test_queue_item(scene, 2, 1, SCENE_BLENDED) &&
                    test_queue_item(scene, 9, UINT32_MAX, SCENE_OPAQUE) &&
                    test_queue_item(scene, 3, 1, SCENE_CUTOUT) &&
                    test_queue_item(scene, 6, UINT32_MAX, SCENE_BLENDED) &&
                    test_queue_item(scene, 5, UINT32_MAX, SCENE_OPAQUE) &&
                    test_queue_item(scene, 5, UINT32_MAX, SCENE_OPAQUE), "sort setup"))
        return;
    scene_update(scene);
    if (!test_check(draw_collect(queue, scene, test_queue_view()) == DRAW_OK && queue->count == 6,
                    "collect opaque and blended objects"))
        return;
    const size_t expected[] = {4, 5, 1, 2, 3, 0};
    for (size_t i = 0; i < queue->count; ++i) {
        test_check(queue->entries[i].node == expected[i], "state, stable ties and depth order");
    }
    test_check(queue->entries[1].key.texture_mesh == UINT64_MAX &&
               queue->entries[1].key.layer_program == UINT32_MAX, "preserve full object names");
}

static void test_queue_ties(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    mesh_t other = TEST_QUEUE_LEVELS.levels[0].mesh;
    texture_t texture = {.id = 1};
    scene_material_t clear = {.blend = SCENE_BLENDED, .opacity = 0};
    if (!test_check(test_queue_item(scene, 3, 1, SCENE_OPAQUE) &&
                    test_queue_item(scene, 4, 1, SCENE_OPAQUE) &&
                    test_queue_item(scene, 5, 1, SCENE_OPAQUE) &&
                    test_queue_item(scene, 6, UINT32_MAX, SCENE_BLENDED) &&
                    test_queue_item(scene, 6, 1, SCENE_BLENDED) &&
                    test_queue_item(scene, 6, 1, SCENE_BLENDED) &&
                    test_queue_item(scene, 6, 1, SCENE_BLENDED), "set up tied surfaces"))
        return;
    test_check(scene_set_drawable(scene, 1, other, texture) == SCENE_OK &&
               scene_set_drawable(scene, 5, other, texture) == SCENE_OK &&
               scene_set_material(scene, 6, clear) == SCENE_OK, "install descending GL names");
    scene_update(scene);
    draw_status_t status = draw_collect(queue, scene, test_queue_view());
    if (!test_check(status == DRAW_OK && queue->count == 6, "skip zero-opacity blends"))
        return;
    const draw_entry_t *entries = queue->entries;
    test_check(entries[0].node == 1 && entries[1].node == 0 && entries[2].node == 2,
               "group meshes within a texture before sorting by depth");
    test_check(entries[3].node == 3 && entries[4].node == 4 && entries[5].node == 5,
               "equal-depth blends retain scene order across texture and mesh names");
}

static void test_queue_lens(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    if (!test_check(test_queue_item(scene, 2, 1, SCENE_OPAQUE), "lens fixture"))
        return;
    scene_update(scene);
    const float invalid[] = {0, -1, NAN, INFINITY};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        draw_view_t view = test_queue_view();
        draw_status_t status = draw_collect(queue, scene, view);
        test_check(status == DRAW_OK && queue->count == 1, "seed lens check with a valid draw");
        view.projection.m[MAT_ORDER + 1] = invalid[i];
        status = draw_collect(queue, scene, view);
        test_check(status == DRAW_ERR_ARG && queue->count == 0, "reject invalid focal length");
    }
    draw_view_t view = test_queue_view();
    view.height_px = 0;
    draw_status_t status = draw_collect(queue, scene, view);
    test_check(status == DRAW_ERR_ARG && queue->count == 0, "reject an empty viewport");
}

static void test_queue_detail(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_view_t view = test_queue_view();
    const scene_detail_t *detail = &TEST_QUEUE_LEVELS;
    if (!test_check(test_queue_item(scene, 10, 1, SCENE_OPAQUE) &&
                    scene_set_detail(scene, 0, detail) == SCENE_OK, "detail setup"))
        return;
    test_check(draw_level(detail, SCENE_MAX_LODS, 9.9f) == 2 &&
               draw_level(detail, 2, 24) == 0 && draw_level(detail, 0, 9) == 2,
               "select fresh and skip across two thresholds");
    test_queue_hysteresis(fixture, view);
    test_queue_history(fixture, view);
    test_queue_culls(fixture, view);
    test_queue_reuse(fixture, view);
    test_queue_invalid_detail(scene);
    test_queue_invalid_limits(scene);
    test_queue_bounds(fixture, view);
}

static void test_queue_hysteresis(test_queue_fixture_t *fixture, draw_view_t view)
{
    assert(fixture);
    const float edge = 9.5f;
    test_check(draw_level(&TEST_QUEUE_LEVELS, 1, edge) == 1 &&
               draw_level(&TEST_QUEUE_LEVELS, 1, nextafterf(edge, 0)) == 2,
               "coarsen only below the lower edge of the band");
    /* For an on-axis unit sphere, pixels = 100 / sqrt(depth^2 - 1). */
    const float starts[] = {8, 12};
    const uint32_t expected[] = {7, 8};
    for (size_t side = 0; side < 2; ++side) {
        uint32_t mesh = test_queue_mesh(fixture, view, starts[side]);
        test_check(mesh == expected[side], "seed hysteresis from outside the band");
        for (size_t i = 0; i < 100; ++i) {
            float radius = i % 2 ? 10.1f : 9.9f;
            float span = 100 / radius;
            mesh = test_queue_mesh(fixture, view, sqrtf(1 + span * span));
            test_check(mesh == expected[side], "one percent noise preserves the queued mesh");
        }
    }
}

static void test_queue_history(test_queue_fixture_t *fixture, draw_view_t view)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    scene_detail_t capped = TEST_QUEUE_LEVELS;
    capped.finest = 1;
    /* At depth 10 the nominal mesh is 7, but a previous 8 stays within the band. */
    test_check(test_queue_mesh(fixture, view, 12) == 8 && test_queue_mesh(fixture, view, 10) == 8,
               "coarse level persists inside the band");
    test_check(scene_set_detail(scene, 0, &capped) == SCENE_OK, "change only the finest level");
    test_check(test_queue_mesh(fixture, view, 10) == 7, "a changed cap discards history");
    test_check(scene_set_detail(scene, 0, &TEST_QUEUE_LEVELS) == SCENE_OK, "restore levels");

    test_check(test_queue_mesh(fixture, view, 12) == 8, "prime coarse mesh before removal");
    test_check(scene_set_detail(scene, 0, NULL) == SCENE_OK, "remove levels");
    test_check(test_queue_mesh(fixture, view, 10) == UINT32_MAX, "submit the base mesh alone");
    test_check(scene_set_detail(scene, 0, &TEST_QUEUE_LEVELS) == SCENE_OK, "restore levels");
    test_check(test_queue_mesh(fixture, view, 10) == 7, "base-only frame discards history");

    test_check(test_queue_mesh(fixture, view, 12) == 8, "prime coarse mesh before culling");
    test_check(test_queue_mesh(fixture, view, 150) == 0 && fixture->queue.count == 0,
               "cull the sphere beyond the far plane");
    test_check(test_queue_mesh(fixture, view, 10) == 7, "culled mesh returns at nominal level");
}

static void test_queue_culls(test_queue_fixture_t *fixture, draw_view_t view)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    float radius = draw_radius_px(vec_make(0, 0, -10), 1, 100);
    test_check(fabsf(radius - 100 / sqrtf(99)) < 1e-5f &&
               draw_radius_px(vec_make(6, 0, -10), 1, 100) > radius &&
               isinf(draw_radius_px(vec_make(0, 0, -1), 1, 100)),
               "perspective projection accounts for off-axis and near-eye spheres");
    scene_detail_t limits = TEST_QUEUE_LEVELS;
    limits.min_radius_px = 11;
    test_check(scene_set_detail(scene, 0, &limits) == SCENE_OK, "set screen cull");
    test_check(test_queue_mesh(fixture, view, 10) == 0 && queue->count == 0,
               "small sphere culled");
    test_check(scene_set_scale(scene, 0, vec_make(2.2f, 1, 1)) == SCENE_OK, "stretch sphere");
    test_check(test_queue_mesh(fixture, view, 10) == UINT32_MAX, "nonuniform scale keeps sphere");
    scene_detail_t distant = {.max_distance_m = 10};
    test_check(scene_set_detail(scene, 0, &distant) == SCENE_OK, "set distance limit");
    test_check(test_queue_mesh(fixture, view, 11) == 0 && queue->count == 0, "distance cull");
    test_check(test_queue_mesh(fixture, view, 10) == UINT32_MAX, "keep mesh at distance limit");
    test_check(scene_set_detail(scene, 0, &TEST_QUEUE_LEVELS) == SCENE_OK, "restore levels");
}

static void test_queue_reuse(test_queue_fixture_t *fixture, draw_view_t view)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    const scene_detail_t *detail = &TEST_QUEUE_LEVELS;
    test_check(scene_set_scale(scene, 0, vec_make(1, 1, 1)) == SCENE_OK, "restore scale");
    test_check(test_queue_mesh(fixture, view, 12) == 8, "first occupant uses coarse mesh");
    test_check(scene_remove(scene, 0) == SCENE_OK, "remove first occupant");
    test_check(test_queue_item(scene, 10, 1, SCENE_OPAQUE) &&
               scene->nodes[0].detail == NULL && scene_set_detail(scene, 0, detail) == SCENE_OK,
               "reuse clears borrowed detail");
    test_check(test_queue_mesh(fixture, view, 10) == 7, "slot reuse discards old hysteresis");
    scene_detail_t replacement = *detail;
    replacement.levels[1].below_px = 10.2f;
    test_check(scene_set_detail(scene, 0, &replacement) == SCENE_OK, "change threshold");
    test_check(test_queue_mesh(fixture, view, 10) == 8, "new thresholds discard old hysteresis");
    test_check(scene_set_detail(scene, 0, detail) == SCENE_OK, "restore threshold");
    test_check(test_queue_mesh(fixture, view, 10) == 7, "restored thresholds select nominal level");
    test_check(test_queue_mesh(fixture, view, 12) == 8, "prime coarse level before mesh swap");
    mesh_t mesh = scene->nodes[0].mesh;
    mesh.vao = 9;
    test_check(scene_set_drawable(scene, 0, mesh, scene->nodes[0].texture) == SCENE_OK,
               "replace the base mesh without changing thresholds");
    test_check(test_queue_mesh(fixture, view, 10) == 7, "a new base VAO resets hysteresis");
}

static void test_queue_invalid_detail(scene_t *scene)
{
    assert(scene && scene->count == 1);
    scene_detail_t bad = TEST_QUEUE_LEVELS;
    bad.count = SCENE_MAX_LODS;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject excessive level count");
    test_check(draw_level(&bad, 1, 17) == 0, "invalid count selects the base mesh");
    bad = TEST_QUEUE_LEVELS;
    bad.levels[1].below_px = 21;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject unordered thresholds");
    bad.levels[1].below_px = 0;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject zero threshold");
    bad = TEST_QUEUE_LEVELS;
    bad.levels[1].mesh.vao = 0;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject missing level mesh");
    bad = TEST_QUEUE_LEVELS;
    bad.levels[1].mesh.index_count = 0;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject empty mesh");
    bad = TEST_QUEUE_LEVELS;
    bad.levels[1].mesh.radius_m = INFINITY;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject infinite mesh radius");
    bad.levels[1].mesh.radius_m = -1;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject negative mesh radius");
    test_check(scene->nodes[0].detail == &TEST_QUEUE_LEVELS, "keep the last valid table");
}

static void test_queue_invalid_limits(scene_t *scene)
{
    assert(scene && scene->count == 1);
    const float invalid[] = {-1, NAN, INFINITY};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        scene_detail_t distance = {.max_distance_m = invalid[i]};
        scene_detail_t size = {.min_radius_px = invalid[i]};
        test_check(scene_set_detail(scene, 0, &distance) == SCENE_ERR_ARG,
                   "reject invalid draw distance");
        test_check(scene_set_detail(scene, 0, &size) == SCENE_ERR_ARG,
                   "reject invalid minimum radius");
    }
    scene_material_t invalid_mode = {.blend = (scene_blend_t)(SCENE_BLENDED + 1)};
    test_check(scene_set_material(scene, 0, invalid_mode) == SCENE_ERR_ARG,
               "reject invalid blend mode");
    const float outside[] = {-1, 1.1f, NAN};
    for (size_t i = 0; i < sizeof(outside) / sizeof(outside[0]); ++i) {
        scene_material_t mask = {.blend = SCENE_CUTOUT, .cutoff = outside[i]};
        scene_material_t blend = {.blend = SCENE_BLENDED, .opacity = outside[i]};
        test_check(scene_set_material(scene, 0, mask) == SCENE_ERR_ARG, "reject invalid cutoff");
        test_check(scene_set_material(scene, 0, blend) == SCENE_ERR_ARG, "reject invalid opacity");
    }
}

static void test_queue_bounds(test_queue_fixture_t *fixture, draw_view_t view)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    scene_detail_t large = TEST_QUEUE_LEVELS;
    large.levels[1].mesh.radius_m = 2.2f;
    large.min_radius_px = 16;
    test_check(scene_set_detail(scene, 0, &large) == SCENE_OK, "install a larger coarse mesh");
    uint32_t base = scene->nodes[0].mesh.vao;
    test_check(test_queue_mesh(fixture, view, 10) == base, "all levels contribute to the bound");
    scene_detail_t limit = {.min_radius_px = 16};
    test_check(scene_set_detail(scene, 0, &limit) == SCENE_OK, "set shear size limit");
    /* Unit shear projects above 16 px on its major axis. Either column alone is below 15. */
    const size_t shear[] = {4, 8, 9};
    for (size_t i = 0; i < sizeof(shear) / sizeof(shear[0]); ++i) {
        mat4_t local = mat_translate(vec_make(0, 0, -10));
        local.m[shear[i]] = 1;
        scene_status_t placed = scene_set_local(scene, 0, local);
        test_check(placed == SCENE_OK, "install shear");
        scene_update(scene);
        draw_status_t status = draw_collect(&fixture->queue, scene, view);
        test_check(status == DRAW_OK && fixture->queue.count == 1, "shear keeps the sphere");
    }
    test_check(scene_set_detail(scene, 0, NULL) == SCENE_OK, "release local bound");
}

static void test_queue_full(test_queue_fixture_t *fixture)
{
    assert(fixture != NULL);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    /* The inverse of the multiplicative hash makes these names share an initial slot. */
    const uint32_t inverse = UINT32_C(340573321);
    size_t groups = (SCENE_MAX_NODES + 1) / 2;
    for (size_t i = 0; i < SCENE_MAX_NODES; ++i) {
        uint32_t id = inverse * (uint32_t)(i % groups + 1);
        bool added = test_queue_item(scene, 4, id, SCENE_OPAQUE);
        if (!test_check(added, "fill with repeated colliding textures"))
            return;
    }
    scene_update(scene);
    draw_view_t view = test_queue_view();
    bool collected = draw_collect(queue, scene, view) == DRAW_OK;
    if (!test_check(collected && queue->count == SCENE_MAX_NODES, "full capacity"))
        return;
    for (size_t i = 0; i < queue->count; ++i) {
        size_t expected = i / 2 + (i % 2) * groups;
        test_check(queue->entries[i].node == expected, "group by first use despite collisions");
    }
    scene_detail_t bad = {.count = SCENE_MAX_LODS};
    scene->nodes[scene->count - 1].detail = &bad;
    collected = draw_collect(queue, scene, view) == DRAW_OK;
    scene->nodes[scene->count - 1].detail = NULL;
    test_check(!collected && queue->count == 0, "failed view has no partial submissions");
}

static void test_queue_shadows(test_queue_fixture_t *fixture)
{
    assert(fixture != NULL);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    if (!test_check(test_queue_item(scene, 3, 1, SCENE_BLENDED) &&
                    test_queue_item(scene, 4, 1, SCENE_CUTOUT) &&
                    test_queue_item(scene, 5, 1, SCENE_OPAQUE), "caster setup"))
        return;
    test_check(scene_set_position(scene, 1, vec_make(99, 0, -4)) == SCENE_OK,
               "move cutout outside the camera");
    test_check(scene_set_material(scene, 2, (scene_material_t){.no_shadow = true}) == SCENE_OK,
               "disable a visible caster");
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 2,
               "no shadow pass skips off-camera entries");
    view.shadows = true;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 3 &&
               queue->entries[0].caster && !queue->entries[0].visible &&
               !queue->entries[1].caster && !queue->entries[2].caster,
               "keep off-camera cutouts and filter transparent or opted-out casters");
}

static void test_queue_pose(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    size_t slot = NN_NONE;
    bool added = test_add_root(scene, &slot, vec_make(8, 0, -4));
    if (!test_check(added, "place animated root outside the camera"))
        return;
    mesh_t mesh = {.vao = 1, .index_count = 6, .radius_m = 1, .skin_vbo = 2, .joint_count = 1};
    scene_status_t status = scene_set_drawable(scene, slot, mesh, (texture_t){.id = 1});
    test_check(status == SCENE_OK, "install animated mesh");
    scene_update(scene);
    mat4_t joint = mat_translate(vec_make(-6, 0, 0));
    draw_skin_t skin = {.matrices = &joint, .count = 1};
    status = scene_capture_ref(scene, &skin.node, slot);
    test_check(status == SCENE_OK, "capture animated node");
    draw_view_t view = test_queue_view();
    view.shadows = true;
    view.skins = &skin;
    view.skin_count = 1;
    draw_status_t result = draw_collect(queue, scene, view);
    const draw_entry_t *entry = &queue->entries[0];
    test_check(result == DRAW_OK && queue->count == 1 && entry->visible && entry->caster &&
               entry->radius_m == 7 && queue->skin_by_slot[slot] == 1,
               "the animated bound reaches the view and the shadow pass");
    view.skin_count = 0;
    result = draw_collect(queue, scene, view);
    test_check(result == DRAW_OK && queue->count == 1 && !entry->visible && entry->caster &&
               entry->radius_m == 1 && !queue->skin_by_slot[slot],
               "an omitted palette restores the off-camera bind pose");
    view.skin_count = 1;
    test_queue_pose_levels(fixture, slot, view);
    ++skin.node.generation;
    result = draw_collect(queue, scene, view);
    test_check(result == DRAW_ERR_ARG && !queue->count, "reject stale animation palette");
}

static void test_queue_pose_levels(test_queue_fixture_t *fixture, size_t slot, draw_view_t view)
{
    assert(fixture && slot < fixture->scene.count && view.skin_count == 1);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    mesh_t base = scene->nodes[slot].mesh;
    scene_detail_t detail = {.count = 1, .levels = {{.mesh = base, .below_px = 20}}};
    mesh_t *coarse = &detail.levels[0].mesh;
    coarse->vao = 7;
    coarse->radius_m = 2;
    test_check(scene_set_position(scene, slot, vec_make(0, 0, -20)) == SCENE_OK,
               "place skin at the detail transition");
    test_check(scene_set_detail(scene, slot, &detail) == SCENE_OK, "attach skinned detail");
    scene_update(scene);
    const draw_entry_t *entry = &queue->entries[0];
    draw_status_t result = draw_collect(queue, scene, view);
    test_check(result == DRAW_OK && queue->count == 1 && entry->mesh.vao == base.vao &&
               entry->radius_m == 8, "pose the largest level before selecting the fine mesh");
    view.skin_count = 0;
    result = draw_collect(queue, scene, view);
    test_check(result == DRAW_OK && queue->count == 1 && entry->mesh.vao == coarse->vao &&
               entry->radius_m == 2, "bind pose falls below the detail threshold");
    view.skin_count = 1;
    ++coarse->joint_count;
    result = draw_collect(queue, scene, view);
    test_check(result == DRAW_ERR_ARG && !queue->count, "reject an incompatible coarse mesh");
    --coarse->joint_count;
    mesh_slot_t level;
    mesh_cache_t cache;
    detail.cache = &cache;
    detail.radius_m = 2;
    detail.max_error_px = 1;
    detail.levels[0].error_m = 1;
    test_check(mesh_cache_init(&cache, &level, 1, 0) == MESH_OK &&
               scene_set_detail(scene, slot, &detail) == SCENE_OK &&
               draw_collect(queue, scene, view) == DRAW_ERR_ARG && !queue->count,
               "a compatible palette still cannot use a cached detail table");
    test_check(scene_set_detail(scene, slot, NULL) == SCENE_OK, "release skinned levels");
}

static uint32_t test_queue_mesh(test_queue_fixture_t *fixture, draw_view_t view, float depth)
{
    assert(fixture != NULL);
    assert(depth > 0);
    scene_t *scene = &fixture->scene;
    scene_status_t moved = scene_set_position(scene, 0, vec_make(0, 0, -depth));
    if (moved != SCENE_OK)
        return 0;
    scene_update(scene);
    draw_queue_t *queue = &fixture->queue;
    draw_status_t status = draw_collect(queue, scene, view);
    if (!test_check(status == DRAW_OK, "collect a one-node view") || queue->count != 1)
        return 0;
    return queue->entries[0].mesh.vao;
}

static void test_queue_cache(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_view_t view = test_queue_view();
    view.shadows = true;
    mesh_cache_t cache = {0};
    mesh_slot_t slots[2] = {0};
    scene_detail_t detail = {
        .count = 2, .cache = &cache, .radius_m = 1, .max_error_px = 1,
        .levels = {{.slot = 0, .error_m = 0.05f}, {.slot = 1, .error_m = 0.1f}}
    };
    if (!test_check(mesh_cache_init(&cache, slots, 2, 100) == MESH_OK &&
                    test_queue_item(scene, 4, 1, SCENE_CUTOUT) &&
                    scene_set_detail(scene, 0, &detail) == SCENE_OK, "cache setup"))
        return;
    scene_detail_t bad = detail;
    bad.levels[1].error_m = bad.levels[0].error_m;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG &&
               scene->nodes[0].detail == &detail, "reject ambiguous error order");
    bad = detail;
    bad.levels[1].slot = cache.count;
    test_check(scene_set_detail(scene, 0, &bad) == SCENE_ERR_ARG, "reject unbound level");
    const draw_history_t *history = fixture->queue.history;
    test_check(test_queue_mesh(fixture, view, 4) == UINT32_MAX &&
               history->requested == 0 && history->level == 2 && fixture->queue.entries[0].caster,
               "empty cache keeps colour and caster on the permanent mesh");
    test_queue_cache_preview(fixture, view);
    mesh_t fine = TEST_QUEUE_LEVELS.levels[0].mesh;
    mesh_t middle = TEST_QUEUE_LEVELS.levels[1].mesh;
    test_check(mesh_cache_admit(&cache, 1, middle, 40) == MESH_OK &&
               mesh_cache_admit(&cache, 0, fine, SIZE_MAX) == MESH_ERR_LIMIT &&
               mesh_cache_admit(&cache, 0, fine, 61) == MESH_ERR_LIMIT &&
               cache.used_bytes == 40 && test_queue_mesh(fixture, view, 4) == middle.vao &&
               history->requested == 0 && history->level == 1,
               "budget and overflow rejection preserve the nearest coarser resident");
    test_queue_residents(fixture, &cache, view);
}

static void test_queue_cache_preview(const test_queue_fixture_t *fixture, draw_view_t view)
{
    assert(fixture && fixture->scene.count == 1);
    const scene_node_t *node = &fixture->scene.nodes[0];
    assert(node->detail && node->detail->cache);
    const draw_history_t *history = &fixture->queue.history[0];
    uint8_t saved[sizeof(*history)];
    memcpy(saved, history, sizeof(saved));
    test_check(draw_preview_level(node, &view) == 0, "preview requests the missing fine mesh");
    scene_node_t copy = *node;
    copy.visible = false;
    test_check(draw_preview_level(&copy, &view) == SCENE_MAX_LODS, "hidden node needs no hint");
    copy.visible = true;
    copy.world = mat_translate(vec_make(0, 0, 50));
    test_check(draw_preview_level(&copy, &view) == SCENE_MAX_LODS,
               "caster behind the eye needs no hint");
    copy.world = node->world;
    scene_detail_t foliage = *node->detail;
    foliage.wind_root_m = -100;
    foliage.wind_response = 1;
    copy.detail = &foliage;
    test_check(draw_preview_level(&copy, &view) == 0, "still foliage requests the fine mesh");
    view.wind_dir.x = 1;
    view.wind_strength_m = 1;
    view.wind_time_s = 1;
    test_check(draw_preview_level(&copy, &view) == SCENE_MAX_LODS,
               "wind carries the preview outside the frustum");
    test_check(memcmp(saved, history, sizeof(saved)) == 0, "preview preserves draw history");
}

static void test_queue_preview(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    mesh_cache_t cache = {0};
    mesh_slot_t slots[2] = {0};
    scene_detail_t detail = {
        .count = 2, .cache = &cache, .radius_m = 1, .max_error_px = 1, .max_distance_m = 12,
        .levels = {{.slot = 0, .error_m = 0.05f}, {.slot = 1, .error_m = 0.1f}}
    };
    scene_t *scene = &fixture->scene;
    draw_view_t view = test_queue_view();
    if (!test_check(mesh_cache_init(&cache, slots, 2, 100) == MESH_OK &&
                    test_queue_item(scene, 16, 1, SCENE_CUTOUT) &&
                    scene_set_detail(scene, 0, &detail) == SCENE_OK, "preview setup"))
        return;
    scene_update(scene);
    const scene_node_t *node = &scene->nodes[0];
    test_check(draw_preview_level(node, &view) == SCENE_MAX_LODS, "too far for a hint");
    view.view = mat_translate(vec_make(0, 0, 8));
    test_check(draw_collect(&fixture->queue, scene, view) == DRAW_OK &&
               fixture->queue.history[0].requested == 1, "actual view wants trim");
    view.view = mat_translate(vec_make(0, 0, 12));
    test_queue_hint_state(fixture, &detail, view);
    scene_detail_t capped = detail;
    capped.finest = 1;
    capped.max_distance_m = 0;
    if (!test_check(scene_set_detail(scene, 0, &capped) == SCENE_OK, "cap preview at trim"))
        return;
    test_check(draw_preview_level(node, &view) == 1, "future view respects cap");
    draw_view_t outside = view;
    outside.view = mat_translate(vec_make(100, 0, 12));
    test_check(draw_preview_level(node, &outside) == SCENE_MAX_LODS, "no hint outside frustum");
    test_queue_hint_priority(scene, &cache, view);
}

static void test_queue_hint_state(const test_queue_fixture_t *fixture,
                                  const scene_detail_t *detail, draw_view_t view)
{
    assert(fixture && detail && detail->cache);
    const scene_t *scene = &fixture->scene;
    const mesh_cache_t *cache = detail->cache;
    assert(cache->count == 2);
    mesh_cache_t other = {0};
    mesh_slot_t slots[2] = {0};
    if (!test_check(mesh_cache_init(&other, slots, 2, 100) == MESH_OK, "second preview cache"))
        return;
    mesh_page_t pages[2] = {0};
    mesh_page_predict(pages, &other, scene, &view);
    if (!test_check(!pages[0].wanted && !pages[1].wanted, "ignore hints for another cache"))
        return;
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].wanted && pages[0].predicted && !pages[1].wanted &&
               fixture->queue.history[0].requested == 1, "approach predicts fine in isolation");
    pages[0].wanted = false;
    pages[0].failed = true;
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].wanted && pages[0].predicted && pages[0].failed,
               "repeated hint does not retry a failed hint");
    pages[0].wanted = false;
    test_check(mesh_page_request(pages, detail, 0) == MESH_OK && pages[0].wanted &&
               !pages[0].failed && !pages[0].predicted && !pages[1].wanted,
               "speculative failure cannot suppress the first real request");
    pages[0].wanted = false;
    pages[0].failed = true;
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].wanted && pages[0].predicted && !pages[0].failed,
               "hint retries a former demand failure");
    pages[0] = (mesh_page_t){0};
    pages[1].wanted = true;
    mesh_page_predict(pages, cache, scene, &view);
    test_check(!pages[0].wanted && !pages[0].predicted, "missing visible page blocks a hint");
    pages[1].failed = true;
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].wanted && pages[0].predicted, "failed visible page allows a hint");
}

static void test_queue_hint_priority(scene_t *scene, mesh_cache_t *cache, draw_view_t view)
{
    assert(scene && scene->count == 1 && scene->nodes[0].detail);
    assert(cache && cache->count == 2);
    const scene_detail_t *capped = scene->nodes[0].detail;
    scene_detail_t fine = *capped;
    fine.finest = 0;
    scene_detail_t wide = fine;
    wide.radius_m = 2;
    mesh_t mesh = TEST_QUEUE_LEVELS.levels[0].mesh;
    if (!test_check(test_queue_item(scene, 16, 1, SCENE_CUTOUT) &&
                    scene_set_detail(scene, 1, &wide) == SCENE_OK &&
                    test_queue_item(scene, 16, 1, SCENE_CUTOUT) &&
                    scene_set_detail(scene, 2, &fine) == SCENE_OK &&
                    mesh_cache_admit(cache, 0, mesh, 60) == MESH_OK, "competing preview slots"))
        return;
    scene_update(scene);
    mesh_page_t pages[2] = {0};
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].wanted && pages[0].predicted && !pages[1].wanted && !pages[1].predicted,
               "only the lower slot is hinted even when encountered second");
    test_check(pages[0].radius_m == 1, "shared hint takes the smaller radius");
    test_check(pages[0].keep, "retain a resident hinted page");
    if (!test_check(scene_set_detail(scene, 0, &fine) == SCENE_OK &&
                    scene_set_detail(scene, 2, capped) == SCENE_OK, "reverse hint order"))
        return;
    pages[0] = (mesh_page_t){0};
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].radius_m == 1 && !pages[1].wanted, "hint is independent of scene order");
    pages[0] = (mesh_page_t){.wanted = true, .keep = true, .radius_m = 2};
    mesh_page_predict(pages, cache, scene, &view);
    test_check(pages[0].wanted && pages[0].keep && !pages[0].predicted && pages[0].radius_m == 2 &&
               pages[1].wanted && pages[1].predicted, "preserve a visible resident and hint next");
}

static void test_queue_residents(test_queue_fixture_t *fixture, mesh_cache_t *cache,
                                 draw_view_t view)
{
    assert(fixture && cache);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_history_t *history = queue->history;
    mesh_t fine = TEST_QUEUE_LEVELS.levels[0].mesh;
    mesh_t middle = TEST_QUEUE_LEVELS.levels[1].mesh;
    /* At depth 6.2 the conservative density is about 19.6 pixels per metre. The
     * first view still requests fine within the band, a fresh queue wants middle. */
    test_check(mesh_cache_admit(cache, 0, fine, 60) == MESH_OK && cache->used_bytes == 100 &&
               test_queue_mesh(fixture, view, 6.2f) == fine.vao &&
               (uint32_t)queue->entries[0].key.texture_mesh == fine.vao,
               "residency misses never overwrite hysteresis or the submitted sort key");
    draw_queue_t *other = calloc(1, sizeof(*other));
    if (test_check(other != NULL, "allocate second queue")) {
        test_check(draw_collect(other, scene, view) == DRAW_OK && other->count == 1 &&
                   other->history[0].requested == 1 && history->requested == 0,
                   "independent nominal decision at the same density");
        free(other);
    }
    test_check(test_queue_mesh(fixture, view, 7) == middle.vao &&
               test_queue_mesh(fixture, view, 6) == middle.vao &&
               test_queue_mesh(fixture, view, 5) == fine.vao, "reverse across the error band");
    view.height_px = 50;
    test_check(test_queue_mesh(fixture, view, 5) == UINT32_MAX && history->requested == 2,
               "smaller render target permits the permanent level");
    test_check(scene_set_scale(scene, 0, vec_make(3, 1, 1)) == SCENE_OK &&
               test_queue_mesh(fixture, view, 5) == fine.vao, "bound nonuniform scale");
    test_check(mesh_cache_evict(cache, 0).vao == fine.vao &&
               !mesh_is_live(mesh_cache_evict(cache, 0)) &&
               test_queue_mesh(fixture, view, 5) == middle.vao &&
               mesh_cache_evict(cache, 1).vao == middle.vao && cache->used_bytes == 0 &&
               test_queue_mesh(fixture, view, 5) == UINT32_MAX, "evict without stale draws");
}

static void test_queue_cache_bounds(test_queue_fixture_t *fixture)
{
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    draw_view_t view = test_queue_view();
    mesh_slot_t slot;
    mesh_cache_t cache;
    scene_detail_t detail = {
        .count = 1, .cache = &cache, .radius_m = 2, .max_error_px = 1000,
        .levels = {{.error_m = 1}}
    };
    mesh_t large = TEST_QUEUE_LEVELS.levels[0].mesh;
    large.radius_m = 3;
    if (!test_check(mesh_cache_init(&cache, &slot, 1, 100) == MESH_OK &&
                    mesh_cache_admit(&cache, 0, large, 100) == MESH_OK &&
                    test_queue_item(scene, 1, 1, SCENE_OPAQUE) &&
                    scene_set_detail(scene, 0, &detail) == SCENE_OK, "shared bounds setup"))
        return;
    test_check(test_queue_mesh(fixture, view, 1) == UINT32_MAX &&
               queue->history[0].requested == 0 && queue->history[0].level == 1,
               "eye inside sphere requests finest but skips an oversized resident");
    /* Side plane distance is (x - depth) / sqrt(2), first 1.77 m and then 2.47 m. */
    test_check(scene_set_position(scene, 0, vec_make(7.5f, 0, -5)) == SCENE_OK, "place at edge");
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].radius_m == 2, "shared bound extends past the coarse mesh");
    test_check(scene_set_drawable(scene, 0, large, scene->nodes[0].texture) == SCENE_OK &&
               scene_set_position(scene, 0, vec_make(8.5f, 0, -5)) == SCENE_OK,
               "replace the permanent mesh with a larger one");
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].radius_m == 3, "replacement can extend past the shared bound");
}

static void test_queue_density(test_queue_fixture_t *fixture, vec3_t position, float scale,
                               float expected)
{
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    mesh_slot_t slots[2];
    mesh_cache_t cache;
    const float margin = 0.01f;
    scene_detail_t detail = {
        .count = 2, .cache = &cache, .radius_m = 1, .max_error_px = 1,
        .levels = {{.slot = 0, .error_m = 1 / (expected + margin)},
                   {.slot = 1, .error_m = 1 / (expected - margin)}}
    };
    if (!test_check(mesh_cache_init(&cache, slots, 2, 0) == MESH_OK &&
                    test_queue_item(scene, 1, 1, SCENE_OPAQUE) &&
                    scene_set_position(scene, 0, position) == SCENE_OK &&
                    scene_set_scale(scene, 0, vec_make(1, scale, 1)) == SCENE_OK &&
                    scene_set_detail(scene, 0, &detail) == SCENE_OK, "pixel density setup"))
        return;
    scene_update(scene);
    test_check(draw_collect(queue, scene, test_queue_view()) == DRAW_OK && queue->count == 1 &&
               queue->history[0].requested == 1, "density falls between expected thresholds");
}

static void test_queue_wind(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    scene_detail_t foliage = {.wind_root_m = -1, .wind_response = 1};
    if (!test_check(test_queue_item(scene, 4, 1, SCENE_CUTOUT) &&
                    scene_set_detail(scene, 0, &foliage) == SCENE_OK &&
                    scene_set_scale(scene, 0, vec_make(1, 2, 1)) == SCENE_OK,
                    "authored foliage setup"))
        return;
    draw_view_t view = test_queue_view();
    view.shadows = true;
    view.wind_dir.x = 1;
    view.wind_strength_m = 0.25f;
    view.wind_time_s = 1;
    if (!test_check(test_queue_mesh(fixture, view, 4) == UINT32_MAX, "draw authored wind"))
        return;
    mat4_t first = queue->entries[0].model;
    mat4_t original = scene->nodes[0].world;
    inspector_t sample = {0};
    test_check(inspector_sample(&sample, scene, queue, INSPECTOR_STAY) == INSPECTOR_OK &&
               test_near_vec(sample.position, mat_translation(first)) &&
               !test_near_vec(sample.position, mat_translation(original)),
               "inspection follows the submitted wind displacement");
    vec3_t root = vec_make(0, -1, 0);
    vec3_t tip = vec_make(0, 1, 0);
    vec3_t bent = mat_mul_point(first, tip);
    test_check(queue->entries[0].caster && fabsf(bent.x) > 0.5f &&
               test_near_vec(mat_mul_point(first, root), mat_mul_point(original, root)) &&
               test_near(mat_mul_point(first, vec_zero()).x, bent.x / 2),
               "fixed root, proportional motion and shared caster");
    test_queue_reflection(fixture, view, bent);
    test_queue_phase(fixture, view, bent);
    test_queue_direction(fixture, view, bent);
}

static void test_queue_reflection(test_queue_fixture_t *fixture, draw_view_t view, vec3_t bent)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    mat4_t original = scene->nodes[0].world;
    vec3_t root = vec_make(0, -1, 0);
    vec3_t tip = vec_make(0, 1, 0);
    view.view = mat_scale(vec_make(1, -1, 1));
    view.height_px /= 2;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               test_near_vec(mat_mul_point(queue->entries[0].model, tip), bent),
               "reflected view samples identical world motion");
    view.wind_time_s = 2;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               mat_mul_point(queue->entries[0].model, tip).x * bent.x < 0 &&
               test_near_vec(mat_mul_point(queue->entries[0].model, root),
                             mat_mul_point(original, root)), "motion advances in reflection");
    view.wind_strength_m = 0;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               !memcmp(&original, &queue->entries[0].model, sizeof(original)) &&
               !memcmp(&original, &scene->nodes[0].world, sizeof(original)),
               "calm restores the exact unmodified simulation transform");
    view.wind_time_s = NAN;
    test_check(draw_collect(queue, scene, view) == DRAW_ERR_ARG && !queue->count,
               "reject nonfinite foliage phase without submitting invalid transforms");
}

static void test_queue_direction(test_queue_fixture_t *fixture, draw_view_t view, vec3_t bent)
{
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    scene_detail_t strong = {.wind_root_m = -1, .wind_response = 2};
    view.wind_dir = vec_make(0, 0, 3);
    if (!test_check(scene_set_detail(scene, 0, &strong) == SCENE_OK &&
                    test_queue_mesh(fixture, view, 4) == UINT32_MAX, "draw wind along Z"))
        return;
    mat4_t original = scene->nodes[0].world;
    vec3_t tip = mat_mul_point(queue->entries[0].model, vec_make(0, 1, 0));
    test_check(test_near_vec(tip, vec_make(0, bent.y, bent.z + 2 * bent.x)),
               "normalise wind direction and double the response along Z");
    view.wind_dir = vec_zero();
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               !memcmp(&original, &queue->entries[0].model, sizeof(original)),
               "positive strength without direction leaves the model rigid");
    view.wind_dir.x = 1;
    view.wind_strength_m = -1;
    test_check(draw_collect(queue, scene, view) == DRAW_ERR_ARG && !queue->count,
               "reject negative wind strength");
    view.wind_strength_m = FLT_MAX;
    test_check(draw_collect(queue, scene, view) == DRAW_ERR_ARG && !queue->count,
               "reject overflowing bend before submission");
}

static void test_queue_phase(test_queue_fixture_t *fixture, draw_view_t view, vec3_t bent)
{
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    const vec3_t positions[] = {{1, 0, -4}, {0, 0, -5}};
    for (size_t i = 0; i < sizeof(positions) / sizeof(positions[0]); ++i) {
        test_check(scene_set_position(scene, 0, positions[i]) == SCENE_OK, "shift wind root");
        scene_update(scene);
        test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
                   !test_near(mat_up_axis(queue->entries[0].model).x, bent.x / 2),
                   "roots separated along X or Z sample different phases");
    }
    test_check(scene_set_position(scene, 0, vec_make(5.6f, 0, -4)) == SCENE_OK,
               "place the unbent sphere outside the right plane");
    scene_update(scene);
    view.shadows = false;
    view.wind_strength_m = 0;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && !queue->count,
               "rest pose misses the frustum");
    view.wind_strength_m = 0.25f;
    view.wind_time_s = 2;
    test_check(draw_collect(queue, scene, view) == DRAW_OK && queue->count == 1 &&
               queue->entries[0].visible, "frustum test includes the bent pose");
}

static void test_queue_wind_limits(test_queue_fixture_t *fixture)
{
    if (!test_queue_reset(fixture))
        return;
    mesh_slot_t slot;
    mesh_cache_t cache;
    if (!test_check(mesh_cache_init(&cache, &slot, 1, 0) == MESH_OK &&
                    test_queue_item(&fixture->scene, 16.75f, 1, SCENE_CUTOUT),
                    "stationary windy node near a transition"))
        return;
    scene_update(&fixture->scene);
    scene_detail_t cached = {
        .count = 1, .cache = &cache, .radius_m = 1.12f, .max_error_px = 18,
        .levels = {{.error_m = 0.26f}}, .wind_response = 1
    };
    /* The rest pose projects to about 63 px/m and its unit sphere to 59 px. */
    scene_detail_t levels = {.count = 1, .wind_response = 1};
    levels.levels[0].mesh = TEST_QUEUE_LEVELS.levels[0].mesh;
    levels.levels[0].below_px = 63;
    scene_detail_t small = {.min_radius_px = 63, .wind_response = 1};
    scene_detail_t limit = {.max_distance_m = 16.8f, .wind_root_m = -1, .wind_response = 1};
    test_check(test_queue_cycle(fixture, &cached, 1), "gusts preserve the cache request");
    test_check(test_queue_cycle(fixture, &levels, 1), "gusts preserve projected radius level");
    test_check(test_queue_cycle(fixture, &small, NN_NONE), "gusts preserve minimum size cull");
    test_check(test_queue_cycle(fixture, &limit, 0), "gusts preserve distance to node origin");
}

static bool test_queue_cycle(test_queue_fixture_t *fixture, const scene_detail_t *detail,
                             size_t expected)
{
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    mat_perspective_t lens = {.fov_y_rad = 1, .aspect = 1, .near_m = 0.1f, .far_m = 100};
    draw_view_t view = {.view = mat_identity(), .height_px = 1080,
                        .wind_dir = {0, 0, 1}, .wind_strength_m = 0.3f};
    if (scene_set_detail(scene, 0, detail) != SCENE_OK ||
        mat_perspective(&view.projection, lens) != MAT_OK)
        return false;
    /* Three seconds at 30 Hz cover a full gust. */
    for (int frame = 0; frame <= 90; ++frame) {
        view.wind_time_s = (float)frame / 30;
        if (draw_collect(queue, scene, view) != DRAW_OK)
            return false;
        if (expected == NN_NONE) {
            if (queue->count)
                return false;
        } else if (queue->count != 1 ||
                   (detail->count && queue->history[0].requested != expected)) {
            return false;
        }
    }
    return true;
}

static void test_queue_presets(test_queue_fixture_t *fixture)
{
    assert(fixture != NULL);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    if (!test_check(test_queue_item(scene, 2, 1, SCENE_OPAQUE), "quality fixture"))
        return;
    draw_view_t view = test_queue_view();
    scene_detail_t capped = TEST_QUEUE_LEVELS;
    test_check(scene_set_detail(scene, 0, &TEST_QUEUE_LEVELS) == SCENE_OK, "uncapped profile");
    test_check(test_queue_mesh(fixture, view, 2) == UINT32_MAX, "uncapped selects the base");
    test_check(test_queue_mesh(fixture, view, 8) == 7, "receding selects middle detail");
    test_check(test_queue_mesh(fixture, view, 8) == 7, "same input selects the same mesh");
    capped.finest = 1;
    capped.levels[1].below_px = 15;
    test_check(scene_set_detail(scene, 0, &capped) == SCENE_OK, "capped profile");
    test_check(draw_level(&capped, 0, 100) == 1, "cap overrides a previously finer level");
    test_check(test_queue_mesh(fixture, view, 2) == 7, "finest cap applies close up");
    test_check(test_queue_mesh(fixture, view, 8) == 8, "lower preset switches sooner");
    view.height_px *= 2;
    test_check(test_queue_mesh(fixture, view, 8) == 7, "uses actual target height");
    scene_detail_t lifted = capped;
    lifted.finest = 0;
    test_check(scene_set_detail(scene, 0, &lifted) == SCENE_OK, "remove cap");
    test_check(test_queue_mesh(fixture, view, 8) == UINT32_MAX, "lifting the cap resets history");
    capped.finest = 3;
    test_check(scene_set_detail(scene, 0, &capped) == SCENE_ERR_ARG, "cap beyond final level");
    test_check(draw_level(&capped, 1, 15) == 0, "invalid cap selects the base mesh");
    test_check(scene_set_detail(scene, 0, NULL) == SCENE_OK, "return to a single mesh");
    test_check(test_queue_mesh(fixture, view, 20) == UINT32_MAX, "single mesh stays available");
}

static void test_queue_inspector(test_queue_fixture_t *fixture)
{
    assert(fixture);
    if (!test_queue_reset(fixture))
        return;
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    inspector_t sample = {0};
    test_check(inspector_sample(&sample, scene, queue, INSPECTOR_STAY) == INSPECTOR_OK &&
               nn_ref_is_none(sample.selected), "empty scene has no selection");
    size_t root = NN_NONE;
    bool ready = test_add_root(scene, &root, vec_make(2, 0, 0)) &&
                 test_queue_item(scene, 5, 10, SCENE_OPAQUE) &&
                 test_queue_item(scene, 8, 11, SCENE_OPAQUE) &&
                 test_queue_item(scene, 40, 12, SCENE_CUTOUT) &&
                 scene_set_parent(scene, 3, root) == SCENE_OK &&
                 scene_set_detail(scene, 3, &TEST_QUEUE_LEVELS) == SCENE_OK &&
                 scene_set_visible(scene, 1, false) == SCENE_OK &&
                 scene_remove(scene, 2) == SCENE_OK;
    if (!test_check(ready, "configure inspected scene"))
        return;
    scene_update(scene);
    draw_view_t view = test_queue_view();
    view.shadows = true;
    test_check(draw_collect(queue, scene, view) == DRAW_OK, "collect inspected draw");
    test_check(inspector_sample(&sample, scene, queue, INSPECTOR_STAY) == INSPECTOR_OK &&
               sample.selected.slot == 1 && !sample.visible && !sample.colour &&
               sample.triangles == 0, "hidden mesh remains inspectable");
    test_check(inspector_sample(&sample, scene, queue, INSPECTOR_PREVIOUS) == INSPECTOR_OK &&
               sample.selected.slot == 3 && sample.parent == root && sample.texture == 12 &&
               sample.material.blend == SCENE_CUTOUT && sample.colour && sample.caster &&
               sample.triangles == 1 && test_near_vec(sample.position, vec_make(2, 0, -40)),
               "inspect queued level and presentation transform across wrap");
    test_queue_reselect(fixture, &sample);
}

static void test_queue_reselect(test_queue_fixture_t *fixture, inspector_t *sample)
{
    assert(fixture && sample);
    scene_t *scene = &fixture->scene;
    draw_queue_t *queue = &fixture->queue;
    test_check(inspector_sample(sample, scene, queue, INSPECTOR_NEXT) == INSPECTOR_OK &&
               sample->selected.slot == 1 && !sample->caster && !sample->colour,
               "inspection wraps past non-drawable root and clears stale flags");
    test_check(inspector_sample(sample, scene, queue, INSPECTOR_NEXT) == INSPECTOR_OK &&
               sample->selected.slot == 3, "inspection skips vacant slot");
    nn_ref_t saved = sample->selected;
    test_check(inspector_sample(sample, scene, NULL, INSPECTOR_NEXT) == INSPECTOR_ERR_ARG &&
               sample->selected.generation == saved.generation, "bad queue keeps selection");
    inspector_t invalid = *sample;
    test_check(inspector_sample(&invalid, scene, queue, (inspector_step_t)3) == INSPECTOR_ERR_ARG &&
               invalid.selected.slot == saved.slot &&
               invalid.selected.generation == saved.generation,
               "invalid inspection step keeps selection");
    draw_view_t view = test_queue_view();
    view.shadows = true;
    test_check(scene_set_position(scene, saved.slot, vec_make(0, 0, 4)) == SCENE_OK,
               "move inspected mesh behind the camera");
    scene_update(scene);
    test_check(draw_collect(queue, scene, view) == DRAW_OK &&
               inspector_sample(sample, scene, queue, INSPECTOR_STAY) == INSPECTOR_OK &&
               sample->selected.slot == saved.slot && sample->caster && !sample->colour,
               "off-camera mesh appears only in the shadow pass");
    bool replaced = scene_remove(scene, 3) == SCENE_OK &&
                    test_queue_item(scene, 10, 13, SCENE_OPAQUE) &&
                    test_queue_item(scene, 11, 14, SCENE_OPAQUE);
    scene_update(scene);
    test_check(replaced && draw_collect(queue, scene, test_queue_view()) == DRAW_OK &&
               inspector_sample(sample, scene, queue, INSPECTOR_STAY) == INSPECTOR_OK &&
               sample->selected.slot == 1 && sample->texture == 10,
               "reused slot cannot inherit a stale selection");
}

static void test_queue_face(void)
{
    mesh_vertex_t vertices[] = {{.px = 1}, {.py = 1}, {.pz = 1}, {.px = -1}};
    uint32_t indices[] = {0, 1, 2, 2, 1, 3};
    mesh_cpu_t cpu = {vertices, indices, 4, 6};
    mesh_t mesh = {.vao = 7, .index_count = 6};
    draw_occluder_t face = {.node = {.slot = 1, .generation = 1}};
    test_check(draw_capture_occluder(&face, mesh, &cpu, 1) == DRAW_OK &&
               face.vao == mesh.vao && nn_ref_is_none(face.node) &&
               vec_near(face.triangle[0], vec_make(0, 0, 1), 0) &&
               vec_near(face.triangle[1], vec_make(0, 1, 0), 0) &&
               vec_near(face.triangle[2], vec_make(-1, 0, 0), 0), "capture second face in order");
    vertices[2].pz = 2;
    test_check(face.triangle[0].z == 1, "occluder owns its positions");
    test_check(draw_capture_occluder(NULL, mesh, &cpu, 0) == DRAW_ERR_ARG &&
               draw_capture_occluder(&face, mesh, NULL, 0) == DRAW_ERR_ARG &&
               draw_capture_occluder(&face, mesh_empty(), &cpu, 0) == DRAW_ERR_ARG &&
               draw_capture_occluder(&face, mesh, &cpu, SIZE_MAX) == DRAW_ERR_ARG,
               "occluder needs storage, a live mesh and a valid face number");
    mesh.index_count = 3;
    test_check(draw_capture_occluder(&face, mesh, &cpu, 1) == DRAW_ERR_ARG,
               "occluder face must belong to the upload");
    mesh.index_count = 6;
    indices[5] = 4;
    test_check(draw_capture_occluder(&face, mesh, &cpu, 1) == DRAW_ERR_ARG &&
               face.triangle[0].z == 1, "bad final index leaves previous face intact");
    indices[5] = 3;
    vertices[3].py = NAN;
    test_check(draw_capture_occluder(&face, mesh, &cpu, 1) == DRAW_ERR_ARG,
               "reject a non-finite corner");
}

static void test_queue_separation(test_queue_fixture_t *fixture, draw_view_t view)
{
    scene_t *scene = &fixture->scene;
    vec3_t small = vec_make(0.125f, 0.125f, 0.125f);
    test_check(scene_set_scale(scene, 1, small) == SCENE_OK &&
               scene_set_position(scene, 1, vec_make(0, 0, -3)) == SCENE_OK &&
               test_queue_mask(fixture, view, false), "small target behind the face is hidden");
    test_check(scene_set_position(scene, 1, vec_make(0, 0, -1.5f)) == SCENE_OK &&
               test_queue_mask(fixture, view, true), "fully contained target in front is visible");
    /* The bottom edge projects 30 px below centre. The cube's nearest depth is 10 m,
     * so its lower edge projects 29.5 px below centre, then 28.5 px below centre. */
    test_check(scene_set_position(scene, 1, vec_make(0, -2.825f, -10.125f)) == SCENE_OK &&
               test_queue_mask(fixture, view, true), "half a pixel inside keeps the draw");
    test_check(scene_set_position(scene, 1, vec_make(0, -2.725f, -10.125f)) == SCENE_OK &&
               test_queue_mask(fixture, view, false), "1.5 pixels inside hides the draw");
    test_check(scene_set_scale(scene, 1, vec_make(1, 1, 1)) == SCENE_OK &&
               scene_set_position(scene, 1, vec_make(0, 0, -15)) == SCENE_OK,
               "restore full-size target");
}

static bool test_queue_mask(test_queue_fixture_t *fixture, draw_view_t view, bool expected)
{
    scene_update(&fixture->scene);
    if (draw_collect(&fixture->queue, &fixture->scene, view) != DRAW_OK)
        return false;
    for (size_t i = 0; i < fixture->queue.count; ++i) {
        const draw_entry_t *entry = fixture->queue.entries + i;
        if (entry->node == 1)
            return entry->caster && entry->visible == expected;
    }
    return false;
}

static void test_queue_occlusion_commands(test_queue_fixture_t *fixture, draw_view_t view)
{
    const draw_occluder_t *face = view.occluder;
    view.commands = &fixture->commands;
    view.occluder = NULL;
    test_check(test_queue_mask(fixture, view, true) && test_queue_mask(fixture, view, true) &&
               view.commands->replays == 1, "unmasked view replays its visible target");
    view.occluder = face;
    test_check(test_queue_mask(fixture, view, false) && test_queue_mask(fixture, view, false) &&
               view.commands->replays == 1, "occlusion bypasses stale and new recordings");
    view.occluder = NULL;
    test_check(test_queue_mask(fixture, view, true) && view.commands->replays == 1 &&
               test_queue_mask(fixture, view, true) && view.commands->replays == 2,
               "disabling occlusion rebuilds a reusable unmasked view");
}

static void test_queue_occlusion_view(test_queue_fixture_t *fixture, draw_view_t view)
{
    scene_t *scene = &fixture->scene;
    test_queue_occlusion_commands(fixture, view);
    test_check(test_queue_mask(fixture, view, false), "hidden colour still casts a shadow");
    test_queue_separation(fixture, view);
    /* Parallax exposes the distant mesh while the whole face stays inside the frustum. */
    view.view = mat_translate(vec_make(-1, 0, 0));
    test_check(test_queue_mask(fixture, view, true), "camera motion reveals the target");
    view.view = mat_identity();
    test_check(test_queue_mask(fixture, view, false), "returning camera restores occlusion");
    test_check(scene_set_visible(scene, 0, false) == SCENE_OK &&
               test_queue_mask(fixture, view, true) && fixture->queue.count == 1,
               "a hidden occluder neither masks nor casts");
    test_check(scene_set_visible(scene, 0, true) == SCENE_OK &&
               test_queue_mask(fixture, view, false), "showing the face restores occlusion");
}

static void test_queue_occlusion(test_queue_fixture_t *fixture)
{
    scene_t *scene = &fixture->scene;
    draw_occluder_t face = {.vao = UINT32_MAX, .triangle = {
        {-0.6f, -0.6f, 0}, {0.6f, -0.6f, 0}, {0, 0.8f, 0}}};
    if (!test_queue_reset(fixture) ||
        !test_check(test_queue_item(scene, 2, 1, SCENE_OPAQUE) &&
                    test_queue_item(scene, 15, 2, SCENE_OPAQUE) &&
                    scene_capture_ref(scene, &face.node, 0) == SCENE_OK, "occlusion fixture"))
        return;
    draw_view_t view = test_queue_view();
    view.shadows = true;
    view.width_px = view.height_px;
    view.occluder = &face;
    test_queue_occlusion_view(fixture, view);
    test_check(scene_set_position(scene, 1, vec_make(2, 0, -15)) == SCENE_OK &&
               test_queue_mask(fixture, view, true), "partly exposed bound remains visible");
    test_check(scene_set_position(scene, 1, vec_make(0, 0, -1)) == SCENE_OK &&
               test_queue_mask(fixture, view, true), "target straddles near plane");
    test_check(scene_set_position(scene, 1, vec_make(0, 0, -15)) == SCENE_OK &&
               scene_set_position(scene, 0, vec_make(1, 0, -2)) == SCENE_OK &&
               test_queue_mask(fixture, view, true), "moving occluder releases target");
    test_check(scene_set_position(scene, 0, vec_make(0, 0, -2)) == SCENE_OK &&
               test_queue_mask(fixture, view, false), "occlusion recomputed on return");
    face.vao--;
    test_check(test_queue_mask(fixture, view, true), "replacement mesh invalidates face");
    face.vao++;
    face.triangle[2].y = -0.8f;
    test_check(test_queue_mask(fixture, view, true), "back-facing triangle ignored");
    face.triangle[2].y = 0.8f;
    face.node.generation++;
    test_check(test_queue_mask(fixture, view, true), "stale occluder ignored");
    face.node.generation--;
    face.triangle[0].z = 1.95f;
    test_check(test_queue_mask(fixture, view, true), "occluder straddles near plane");
    face.triangle[0].z = 0;
    scene_material_t cutout = {.blend = SCENE_CUTOUT, .cutoff = 0.5f};
    test_check(scene_set_material(scene, 0, cutout) == SCENE_OK &&
               test_queue_mask(fixture, view, true), "cutout cannot hide a colour draw");
}
