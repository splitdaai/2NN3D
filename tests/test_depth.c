/* test_depth.c: exercise depth coverage independently of the display backend. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "nn3d/depth.h"
#include "test.h"

typedef struct {
    depth_pyramid_t pyramid;
    scene_t scene;
    draw_queue_t queue;
    draw_commands_t commands;
    draw_view_t view;
    size_t left;
    size_t right;
    size_t target;
} test_depth_t;

/* Check six conservative limits against a single source and a unit-radius target. */
static void test_depth_guards(test_depth_t *fixture);

/* Build two independent triangles from six borrowed positions. Keep the target visible. */
static bool test_depth_visible(test_depth_t *fixture, const vec3_t *points, vec3_t target,
                               float radius);

/* Use a rectangular panel at the given depth with fixed lower and left edges. */
static bool test_depth_panel(test_depth_t *fixture, vec3_t upper, vec3_t target, float radius);

/* Attempt malformed captures without overwriting a valid source. */
static void test_depth_invalid(void);

/* A joined upload uses local indices in both parts and rejects a stale second part. */
static void test_depth_parts(void);

/* Set up two overlapping wall panels hiding one smaller distant object. */
static bool test_depth_setup(test_depth_t *fixture);

/* Check the drawn object, caster flag and total culls after a fresh collection. */
static bool test_depth_frame(test_depth_t *fixture, bool hidden);

/* Disabling occlusion must restore a draw even with unchanged recorded inputs. */
static void test_depth_recording(test_depth_t *fixture);

/* Move the camera, source and object independently in consecutive frames. */
static void test_depth_motion(test_depth_t *fixture);

/* Try surfaces that cannot guarantee opaque coverage. */
static void test_depth_gaps(test_depth_t *fixture);

void test_depth_run(void)
{
    test_depth_invalid();
    test_depth_parts();
    test_depth_t *fixture = calloc(1, sizeof(*fixture));
    if (test_check(fixture && test_depth_setup(fixture), "depth: prepare overlapping walls")) {
        test_depth_recording(fixture);
        test_depth_motion(fixture);
        test_depth_gaps(fixture);
        test_depth_guards(fixture);
    }
    free(fixture);
}

static void test_depth_invalid(void)
{
    mesh_vertex_t vertex = {.px = 1};
    uint32_t indices[] = {0, 0, 0};
    mesh_cpu_t cpu = {.vertices = &vertex, .indices = indices, .vertex_count = 1, .index_count = 3};
    mesh_t mesh = {.vao = 7, .index_count = 3};
    depth_source_t source = {.count = 6};
    indices[1] = 1;
    test_check(depth_capture(&source, mesh, &cpu) == DRAW_ERR_ARG && source.count == 6,
               "depth: reject bad vertex index");
    indices[1] = 0;
    vertex.px = NAN;
    test_check(depth_capture(&source, mesh, &cpu) == DRAW_ERR_ARG && source.count == 6,
               "depth: reject nonfinite source");
    vertex.px = 1;
    mesh.index_count = 6;
    test_check(depth_capture(&source, mesh, &cpu) == DRAW_ERR_ARG && source.count == 6,
               "depth: reject unmatched upload");
}

static void test_depth_parts(void)
{
    mesh_vertex_t a = {.px = 1};
    mesh_vertex_t b = {.px = 2};
    uint32_t indices[] = {0, 0, 0};
    mesh_cpu_t parts[] = {
        {.vertices = &a, .indices = indices, .vertex_count = 1, .index_count = 3},
        {.vertices = &b, .indices = indices, .vertex_count = 1, .index_count = 3}
    };
    mesh_t mesh = {.vao = 7, .index_count = 6, .part_tints = true};
    depth_source_t source = {0};
    test_check(depth_capture_parts(&source, mesh, parts, 2) == DRAW_OK &&
               source.count == 6 && source.points[2].x == 1 && source.points[3].x == 2,
               "depth: join local indices in upload order");
    b.px = NAN;
    test_check(depth_capture_parts(&source, mesh, parts, 2) == DRAW_ERR_ARG &&
               source.count == 6 && source.points[3].x == 2,
               "depth: failed second part preserves the prior capture");
}

static bool test_depth_setup(test_depth_t *fixture)
{
    assert(fixture);
    mesh_vertex_t vertices[] = {
        {.px = -1, .py = -1}, {.px = 1, .py = -1}, {.px = 1, .py = 1}, {.px = -1, .py = 1}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    mesh_cpu_t cpu = {.vertices = vertices, .indices = indices,
                      .vertex_count = 4, .index_count = 6};
    mesh_t panel = {.vao = 7, .index_count = 6, .radius_m = mesh_radius(&cpu)};
    texture_t white = {.id = 1};
    scene_t *scene = &fixture->scene;
    depth_source_t *sources = fixture->pyramid.sources;
    mat_perspective_t lens = {.fov_y_rad = 1, .aspect = 1, .near_m = 0.1f, .far_m = 40};
    fixture->view = (draw_view_t){.view = mat_identity(), .height_px = 512, .shadows = true};
    if (scene_init(scene) != SCENE_OK ||
        mat_perspective(&fixture->view.projection, lens) != MAT_OK ||
        depth_capture(sources, panel, &cpu) != DRAW_OK)
        return false;
    sources[1] = sources[0];
    return test_add_root(scene, &fixture->left, vec_make(-0.8f, 0, -4)) &&
           test_add_root(scene, &fixture->right, vec_make(0.8f, 0, -4)) &&
           test_add_root(scene, &fixture->target, vec_make(0, 0, -10)) &&
           scene_set_drawable(scene, fixture->left, panel, white) == SCENE_OK &&
           scene_set_drawable(scene, fixture->right, panel, white) == SCENE_OK &&
           scene_set_drawable(scene, fixture->target, panel, white) == SCENE_OK &&
           scene_set_scale(scene, fixture->target, vec_make(0.65f, 0.65f, 0.65f)) == SCENE_OK &&
           scene_capture_ref(scene, &sources[0].node, fixture->left) == SCENE_OK &&
           scene_capture_ref(scene, &sources[1].node, fixture->right) == SCENE_OK;
}

static bool test_depth_frame(test_depth_t *fixture, bool hidden)
{
    assert(fixture);
    draw_queue_t *queue = &fixture->queue;
    scene_t *scene = &fixture->scene;
    draw_view_t view = fixture->view;
    scene_update(scene);
    if (draw_collect(queue, scene, view) != DRAW_OK)
        return false;
    depth_view_t raster = {.clip = mat_mul(view.projection, view.view),
                           .width_px = view.height_px, .height_px = view.height_px};
    depth_filter(&fixture->pyramid, queue, scene, raster);
    if (fixture->pyramid.hidden != (size_t)hidden)
        return false;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (entry->node == fixture->target)
            return entry->visible != hidden && entry->caster;
    }
    return false;
}

static void test_depth_recording(test_depth_t *fixture)
{
    assert(fixture);
    fixture->view.commands = &fixture->commands;
    test_check(test_depth_frame(fixture, true), "depth: hide target in recorded queue");
    draw_queue_t *queue = &fixture->queue;
    bool visible = false;
    if (draw_collect(queue, &fixture->scene, fixture->view) == DRAW_OK) {
        for (size_t i = 0; i < queue->count; ++i) {
            const draw_entry_t *entry = &queue->entries[i];
            if (entry->node == fixture->target)
                visible = entry->visible;
        }
    }
    test_check(visible, "depth: disabling coverage restores an unchanged target");
    fixture->view.commands = NULL;
}

static void test_depth_motion(test_depth_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    size_t target = fixture->target;
    size_t right = fixture->right;
    test_check(test_depth_frame(fixture, true), "depth: union of opaque faces retains caster");
    fixture->view.view = mat_translate(vec_make(-3.2f, 0, 0));
    test_check(test_depth_frame(fixture, false), "depth: camera motion invalidates coverage");
    fixture->view.view = mat_identity();
    test_check(scene_set_position(scene, target, vec_make(0, 0, -4)) == SCENE_OK &&
               test_depth_frame(fixture, false), "depth: equal depth stays visible");
    test_check(scene_set_position(scene, target, vec_make(0, 0, -1)) == SCENE_OK &&
               test_depth_frame(fixture, false), "depth: near crossing stays visible");
    test_check(scene_set_position(scene, target, vec_make(0, 0, -10)) == SCENE_OK &&
               test_depth_frame(fixture, true), "depth: return behind both panels");
    test_check(scene_set_position(scene, right, vec_make(1.3f, 0, -4)) == SCENE_OK &&
               test_depth_frame(fixture, false), "depth: preserve a slit between panels");
    test_check(scene_set_position(scene, right, vec_make(0.8f, 0, -4)) == SCENE_OK &&
               test_depth_frame(fixture, true), "depth: recover coverage after motion");
}

static void test_depth_gaps(test_depth_t *fixture)
{
    assert(fixture);
    scene_t *scene = &fixture->scene;
    size_t left = fixture->left;
    scene_material_t mask = scene_material_default();
    mask.blend = SCENE_CUTOUT;
    mask.cutoff = 0.5f;
    test_check(scene_set_material(scene, left, mask) == SCENE_OK &&
               test_depth_frame(fixture, false), "depth: ignore cutouts");
    test_check(scene_set_material(scene, left, scene_material_default()) == SCENE_OK &&
               scene_set_euler(scene, left, vec_make(0, MAT_PI, 0)) == SCENE_OK &&
               test_depth_frame(fixture, false), "depth: ignore back faces");
    test_check(scene_set_euler(scene, left, vec_zero()) == SCENE_OK &&
               scene_set_visible(scene, left, false) == SCENE_OK &&
               test_depth_frame(fixture, false), "depth: ignore missing contributors");
    test_check(scene_set_visible(scene, left, true) == SCENE_OK &&
               test_depth_frame(fixture, true), "depth: restore contributor");
    depth_source_t *source = fixture->pyramid.sources;
    ++source->mesh.ebo;
    test_check(test_depth_frame(fixture, false), "depth: reject replaced index buffer");
    --source->mesh.ebo;
    ++source->node.generation;
    test_check(test_depth_frame(fixture, false), "depth: reject stale source");
}

static void test_depth_guards(test_depth_t *fixture)
{
    static const vec3_t split[] = {
        {-3.6f, -3.6f, -4}, {3.6f, -3.6f, -4}, {3.6f, 3.6f, -4},
        {-3.5f, 3.4f, -4}, {-3.4f, 3.5f, -4}, {-3.6f, 3.6f, -4}
    };
    static const vec3_t slope[] = {
        {-1.6f, -1.6f, -2}, {16, -16, -20}, {16, 16, -20},
        {-1.6f, -1.6f, -2}, {16, 16, -20}, {-1.6f, 1.6f, -2}
    };
    mat_perspective_t lens = {.fov_y_rad = MAT_PI / 2, .aspect = 1, .near_m = 0.1f, .far_m = 40};
    fixture->view = (draw_view_t){.view = mat_identity(), .height_px = 4096, .shadows = true};
    fixture->pyramid.sources[1] = (depth_source_t){0};
    if (!test_check(mat_perspective(&fixture->view.projection, lens) == MAT_OK,
                    "depth: square guard view"))
        return;
    test_check(test_depth_visible(fixture, split, vec_make(-4, 4, -10), 0.3f),
               "depth: separate triangles leave a gap across the diagonal");
    test_check(test_depth_panel(fixture, vec_make(1.84f, 3.6f, -4), vec_make(4.54f, 0, -10), 0.1f),
               "depth: covering the cell centre does not cover its right edge");
    test_check(test_depth_visible(fixture, slope, vec_make(4.8f, 0, -8), 0.1f),
               "depth: tilted wall ends behind the target");
    test_check(test_depth_panel(fixture, vec_make(3.6f, 1.88f, -4), vec_make(0, 0, -10), 3.29f),
               "depth: an uncovered child leaves the parent open");
    test_check(test_depth_panel(fixture, vec_make(1.88f, 3.6f, -4), vec_make(4.5f, 0, -10), 0.25f),
               "depth: the last column exposes the target");
    test_check(test_depth_panel(fixture, vec_make(3.6f, 3.6f, -4), vec_make(0, 0, -4.054f), 0.05f),
               "depth: a four millimetre gap is within the 16-bit depth margin");
}

static bool test_depth_panel(test_depth_t *fixture, vec3_t upper, vec3_t target, float radius)
{
    vec3_t lower = vec_make(-3.6f, -3.6f, upper.z);
    vec3_t points[] = {
        lower, {upper.x, lower.y, upper.z}, upper, lower, upper, {lower.x, upper.y, upper.z}
    };
    return test_depth_visible(fixture, points, target, radius);
}

static bool test_depth_visible(test_depth_t *fixture, const vec3_t *points, vec3_t target,
                               float radius)
{
    assert(fixture && points);
    mesh_vertex_t vertices[6] = {0};
    for (size_t i = 0; i < 6; ++i) {
        vec3_t p = points[i];
        vertices[i] = (mesh_vertex_t){.px = p.x, .py = p.y, .pz = p.z};
    }
    uint32_t indices[] = {0, 1, 2, 3, 4, 5};
    mesh_cpu_t cpu = {.vertices = vertices, .indices = indices,
                      .vertex_count = 6, .index_count = 6};
    mesh_t wall = {.vao = 7, .index_count = 6, .radius_m = mesh_radius(&cpu)};
    mesh_t unit = {.vao = 8, .index_count = 3, .radius_m = 1};
    texture_t white = {.id = 1};
    scene_t *scene = &fixture->scene;
    depth_source_t *source = fixture->pyramid.sources;
    vec3_t scale = vec_make(radius, radius, radius);
    return scene_init(scene) == SCENE_OK && depth_capture(source, wall, &cpu) == DRAW_OK &&
           test_add_root(scene, &fixture->left, vec_zero()) &&
           test_add_root(scene, &fixture->target, target) &&
           scene_set_drawable(scene, fixture->left, wall, white) == SCENE_OK &&
           scene_set_drawable(scene, fixture->target, unit, white) == SCENE_OK &&
           scene_set_scale(scene, fixture->target, scale) == SCENE_OK &&
           scene_capture_ref(scene, &source->node, fixture->left) == SCENE_OK &&
           test_depth_frame(fixture, false);
}
