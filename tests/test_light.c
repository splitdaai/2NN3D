/* test_light.c: photometry, cone limits and stable per-mesh selection. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "../src/gfx/light_tiles.h"
#include "nn3d/light.h"
#include "test.h"

enum {
    LIGHT_TEST_COUNT = LIGHTS_PER_DRAW + 3,
    LIGHT_TEST_STEPS = 4096
};
static const float LIGHT_TAPER_LIMIT = 1e-6f;

typedef struct {
    const char *name;
    light_t light;
} test_light_case_t;

/* Reject one invalid field at a time on otherwise valid emitters. */
static void test_light_invalid(void);

/* Check storage size before inspecting entries, including invalid later entries. */
static void test_light_list(void);

/* Verify the range taper, inverse square, singularity cap and invalid input. */
static void test_light_window(void);

/* Verify spot orientation and angular boundaries. */
static void test_light_spot(void);

/* Select a stable nearest subset across the capacity boundary and transformed bounds. */
static void test_light_selection(void);

/* Check scaled parent transforms and the precision of touching sphere tests. */
static void test_light_bounds(void);

/* A light on the stretched surface must survive an asymmetric shear along any axis. */
static void test_light_shear(void);

/* Stable ties at capacity must still yield immediately to a closer light. */
static void test_light_ties(void);

/* Check whether the last of the borrowed emitters displaces the cutoff tie. */
static bool test_light_has_order(light_list_t list, bool closer);

/* Compare complete ordered selections for a moving 256-lamp field. */
static void test_light_moving_clusters(void);

/* Exercise slice boundaries, large transforms, tie order and linear fallbacks. */
static void test_light_cluster_limits(void);

/* Verify candidate pruning never drops a light or changes its rank. */
static bool test_light_matches(light_clusters_t *clusters, mat4_t world, float radius);

/* Verify depth separation, camera-relative tile selection and overflow recovery. */
static void test_light_tiles(void);

/* Require slots to match a normalized camera ray before and after clipping boundaries. */
static void test_light_edges(light_tiles_t *tiles, mat4_t clip);

/* Check conservative off-axis projection in the supplied perspective view using borrowed tiles. */
static void test_light_off_axis(light_tiles_t *tiles, mat4_t clip);

void test_light_run(void)
{
    test_light_invalid();
    test_light_list();
    test_light_window();
    test_light_spot();
    test_light_selection();
    test_light_bounds();
    test_light_shear();
    test_light_ties();
    test_light_moving_clusters();
    test_light_cluster_limits();
    test_light_tiles();
}

static void test_light_invalid(void)
{
    static const test_light_case_t cases[] = {
        {.name = "NaN position", .light = {.range_m = 1, .position.z = NAN}},
        {.name = "NaN colour", .light = {.range_m = 1, .color.x = NAN}},
        {.name = "negative red", .light = {.range_m = 1, .color.x = -1}},
        {.name = "negative green", .light = {.range_m = 1, .color.y = -1}},
        {.name = "negative blue", .light = {.range_m = 1, .color.z = -1}},
        {.name = "NaN intensity", .light = {.range_m = 1, .intensity = NAN}},
        {.name = "negative intensity", .light = {.range_m = 1, .intensity = -1}},
        {.name = "zero range", .light = {.range_m = 0}},
        {.name = "negative range", .light = {.range_m = -1}},
        {.name = "infinite range", .light = {.range_m = INFINITY}},
        {.name = "red overflow", .light = {.range_m = 1, .color.x = 2, .intensity = FLT_MAX}},
        {.name = "green overflow", .light = {.range_m = 1, .color.y = 2, .intensity = FLT_MAX}},
        {.name = "blue overflow", .light = {.range_m = 1, .color.z = 2, .intensity = FLT_MAX}},
        {.name = "unknown type", .light = {.type = (light_type_t)2, .range_m = 1,
            .direction.z = -1, .outer_rad = 1}},
        {.name = "nonfinite axis", .light = {.type = LIGHT_SPOT, .range_m = 1,
            .direction.x = INFINITY, .outer_rad = 1}},
        {.name = "negative inner angle", .light = {.type = LIGHT_SPOT, .range_m = 1,
            .direction.z = -1, .inner_rad = -0.1f, .outer_rad = 1}},
        {.name = "spot wider than hemisphere", .light = {.type = LIGHT_SPOT, .range_m = 1,
            .direction.z = -1, .outer_rad = 1.6f}},
        {.name = "indistinguishable angles", .light = {.type = LIGHT_SPOT, .range_m = 1,
            .direction.z = -1, .outer_rad = 1e-6f}}
    };
    test_check(!light_is_valid(NULL), "missing emitter");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        test_check(!light_is_valid(&cases[i].light), cases[i].name);
    light_t bright = {.range_m = 1, .color.y = 1, .intensity = FLT_MAX};
    test_check(light_is_valid(&bright), "largest finite radiance");
}

static void test_light_list(void)
{
    light_list_t list = {0};
    test_check(light_list_is_valid(list), "no local lights");
    list.count = 1;
    test_check(!light_list_is_valid(list), "missing array");
    size_t out[LIGHTS_PER_DRAW] = {0};
    test_check(light_select(out, list, mat_identity(), 1) == 0, "no storage for selection");
    light_t entries[] = {{.range_m = 1}, {.range_m = 1}};
    list.lights = entries;
    list.count = SIZE_MAX / sizeof(entries[0]) + 1;
    test_check(!light_list_is_valid(list), "unrepresentable array size");
    list.count = sizeof(entries) / sizeof(entries[0]);
    test_check(light_list_is_valid(list), "both emitters valid");
    entries[1].position.y = NAN;
    test_check(!light_list_is_valid(list), "second light has NaN position");
    entries[1] = (light_t){0};
    test_check(!light_list_is_valid(list), "second light has zero range");
    entries[1] = (light_t){.range_m = 1, .type = LIGHT_SPOT, .outer_rad = 1};
    test_check(!light_list_is_valid(list), "second light has no spot direction");
    list.count = 1;
    test_check(light_list_is_valid(list), "ignore invalid entry beyond count");
    entries[0].range_m = 0;
    list.count = 0;
    test_check(light_list_is_valid(list), "retained array ignored at zero");
}

static void test_light_window(void)
{
    float near = light_attenuation(1, 100);
    float far = light_attenuation(2, 100);
    test_check(test_near(near, 1) && test_near(near / far, 4), "inverse square");
    float last = light_attenuation(0, 1);
    test_check(last == 10000 && light_attenuation(0.005f, 1) == last, "one centimetre cap");
    test_check(test_near(light_attenuation(1, 2), 0.87890625f), "quartic window at half range");
    bool monotone = isfinite(last) && last > near;
    for (size_t i = 1; i <= LIGHT_TEST_STEPS; i++) {
        float current = light_attenuation((float)i / (float)LIGHT_TEST_STEPS, 1);
        monotone = monotone && current <= last && current >= 0;
        last = current;
    }
    test_check(monotone && last == 0 && light_attenuation(2, 1) == 0, "range cutoff");
    test_check(light_attenuation(0.9999f, 1) < LIGHT_TAPER_LIMIT, "smooth at cutoff");
    test_check(light_attenuation(-0.5f, 1) == 0 && light_attenuation(1, 0) == 0 &&
               light_attenuation(NAN, 1) == 0 && light_attenuation(1, INFINITY) == 0,
               "invalid light distances");
}

static void test_light_spot(void)
{
    light_t light = {.range_m = 1};
    test_check(light_is_valid(&light) && light_cone(&light, -1) == 1, "omnidirectional");
    light.type = LIGHT_SPOT;
    light.inner_rad = 0.2f;
    light.outer_rad = 0.6f;
    test_check(!light_is_valid(&light), "spot requires direction");
    light.direction = vec_up();
    float inner = cosf(light.inner_rad);
    float outer = cosf(light.outer_rad);
    test_check(light_is_valid(&light) && light_cone(&light, inner) == 1 &&
               light_cone(&light, 1) == 1, "spot core");
    test_check(light_cone(&light, outer) == 0 && light_cone(&light, -1) == 0,
               "outside spot");
    test_check(test_near(light_cone(&light, (inner + outer) * 0.5f), 0.5f), "fade midpoint");
    float quarter = outer + (inner - outer) * 0.25f;
    test_check(test_near(light_cone(&light, quarter), 0.15625f), "smooth fade at quarter");
    test_check(light_cone(&light, NAN) == 0 && light_cone(NULL, 1) == 0, "invalid cone input");
    light.direction.y = 1e30f;
    test_check(light_is_valid(&light), "large finite direction");
    light.direction.y = 1e-30f;
    test_check(light_is_valid(&light), "small finite direction");
    light.outer_rad = light.inner_rad;
    test_check(!light_is_valid(&light), "zero cone width");
}

static void test_light_selection(void)
{
    size_t out[LIGHTS_PER_DRAW] = {0};
    light_t lights[LIGHT_TEST_COUNT] = {0};
    for (size_t i = 0; i < LIGHT_TEST_COUNT; i++) {
        lights[i] = (light_t){.range_m = LIGHT_TEST_COUNT};
        lights[i].position.x = (float)(LIGHT_TEST_COUNT - i);
    }
    lights[LIGHT_TEST_COUNT - 1].range_m = 0.5f;
    light_list_t list = {.lights = lights, .count = LIGHT_TEST_COUNT};
    size_t n = light_select(out, list, mat_identity(), 0);
    bool ordered = n == LIGHTS_PER_DRAW;
    for (size_t i = 0; i < n; i++)
        ordered = ordered && out[i] == LIGHT_TEST_COUNT - 2 - i;
    test_check(ordered, "nearest touching lights only");
    mat4_t world = mat_mul(mat_translate(vec_make(5, 0, 0)), mat_scale(vec_make(1, 1, -2)));
    lights[0] = (light_t){.position = {2, 0, 0}, .range_m = 1};
    lights[1] = (light_t){.position = {8, 0, 0}, .range_m = 1};
    lights[2] = (light_t){.position = {8.001f, 0, 0}, .range_m = 1};
    list.count = 3;
    n = light_select(out, list, world, 1);
    test_check(n == 2 && out[0] == 0 && out[1] == 1, "scaled tangency and stable ties");
    test_check(light_select(out, (light_list_t){0}, world, 1) == 0, "empty list");
    test_check(light_select(NULL, list, world, 1) == 0, "missing output array");
    lights[0] = (light_t){.range_m = 1, .position.z = 2};
    lights[1] = (light_t){.range_m = 1, .position.z = 0.25f};
    lights[2] = (light_t){.range_m = 1, .position.z = -0.125f};
    n = light_select(out, list, mat_identity(), 0);
    test_check(n == 2 && out[0] == 2 && out[1] == 1, "depth changes reach and order");
    test_check(light_select(out, list, mat_identity(), -0.5f) == 0, "negative sphere radius");
    test_check(light_select(out, list, mat_identity(), INFINITY) == 0, "infinite sphere radius");
    lights[0].range_m = -4;
    list.count = 1;
    test_check(light_select(out, list, mat_identity(), 0) == 0, "no squared negative reach");
}

static void test_light_bounds(void)
{
    size_t out[LIGHTS_PER_DRAW] = {0};
    light_t lights[LIGHTS_PER_DRAW + 1] = {0};
    for (size_t i = 0; i < LIGHTS_PER_DRAW; i++)
        lights[i] = (light_t){.position = {4.25f, 0, 0}, .range_m = 0.1f};
    lights[LIGHTS_PER_DRAW] = (light_t){.position = {5, 0, 0}, .range_m = 2};
    /* Rotating the local unit sphere before applying the parent's scale cannot
     * increase its maximum world radius beyond four. */
    mat4_t parent = mat_scale(vec_make(4, 1, 1));
    mat4_t child = mat_rotate_z(0.4f);
    mat4_t world = mat_mul(parent, child);
    light_list_t list = {.lights = lights, .count = LIGHTS_PER_DRAW + 1};
    size_t n = light_select(out, list, world, 1);
    test_check(n == 1 && out[0] == LIGHTS_PER_DRAW, "rotated child keeps reaching light");
    n = light_select(out, list, mat_mul(child, parent), 1);
    test_check(n == 1 && out[0] == LIGHTS_PER_DRAW, "rotated parent keeps reaching light");

    list.count = 1;
    /* A symmetric shear stretches the diagonal by two. Both basis vectors are shorter. */
    world = mat_identity();
    world.m[1] = 1;
    world.m[MAT_ORDER] = 1;
    lights[0] = (light_t){.position = {2, 0, 0}, .range_m = 0.25f};
    test_check(light_select(out, list, world, 1) == 1, "off-diagonal stretch reaches light");
    /* This basis has stretch sqrt(2). The emitter reaches the sphere by less than
     * one float spacing at that radius. */
    world = mat_identity();
    world.m[1] = 1;
    world.m[MAT_ORDER] = -1;
    lights[0] = (light_t){.position = {1.5f, 0, 0}, .range_m = 0.08578645f};
    test_check(light_select(out, list, world, 1) == 1, "near tangent at irrational stretch");

    lights[0] = (light_t){.position = {2, 0, 0}, .range_m = 0.5f};
    world = mat_scale(vec_make(1e20f, 1, 1));
    test_check(light_select(out, list, world, 1e-20f) == 0, "large finite scale");
    lights[0].position.x = 1;
    world = mat_scale(vec_make(1e-24f, 1e-24f, 1e-24f));
    test_check(light_select(out, list, world, 1e24f) == 1, "small finite scale");
}

static void test_light_shear(void)
{
    static const vec3_t axes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const size_t count = sizeof(axes) / sizeof(axes[0]);
    size_t out[LIGHTS_PER_DRAW] = {0};
    light_t light = {.range_m = 0.1f};
    light_list_t list = {.lights = &light, .count = 1};
    /* The unit diagonal maps to (3, -1) / sqrt(2) in the chosen plane.
     * Its length sqrt(5) exceeds the longest column (2) by more than the range. */
    for (size_t i = 0; i < count; i++) {
        for (size_t j = 0; j < count; j++) {
            if (i == j)
                continue;
            mat4_t world = mat_identity();
            world.m[i * MAT_ORDER + i] = 2;
            world.m[j * MAT_ORDER + i] = -1;
            vec3_t diagonal = vec_normalize(vec_sub(axes[i], axes[j]));
            light.position = mat_mul_dir(world, diagonal);
            test_check(light_select(out, list, world, 1) == 1, "asymmetric shear reaches light");
        }
    }
}

static void test_light_ties(void)
{
    light_t lights[LIGHTS_PER_DRAW + 1] = {0};
    for (size_t i = 0; i <= LIGHTS_PER_DRAW; i++) {
        lights[i] = (light_t){
            .type = i % 2 ? LIGHT_POINT : LIGHT_SPOT,
            .position = {4, 0, 0}, .direction = {-1, 0, 0}, .outer_rad = 1, .range_m = 4
        };
    }
    light_list_t list = {.lights = lights, .count = LIGHTS_PER_DRAW + 1};
    for (size_t step = 0; step < 3; step++) {
        bool closer = step == 1;
        lights[LIGHTS_PER_DRAW].position.x = closer ? nextafterf(4, 0) : 4;
        test_check(test_light_has_order(list, closer), "stable ties at capacity");
    }
}

static bool test_light_has_order(light_list_t list, bool closer)
{
    size_t out[LIGHTS_PER_DRAW] = {0};
    size_t count = light_select(out, list, mat_identity(), 0);
    if (count != LIGHTS_PER_DRAW)
        return false;
    for (size_t i = 0; i < count; i++) {
        size_t previous = i ? i - 1 : LIGHTS_PER_DRAW;
        if (out[i] != (closer ? previous : i))
            return false;
    }
    return true;
}

static bool test_light_matches(light_clusters_t *clusters, mat4_t world, float radius)
{
    size_t expected[LIGHTS_PER_DRAW];
    size_t actual[LIGHTS_PER_DRAW];
    size_t count = light_select(expected, clusters->list, world, radius);
    size_t selected = light_clusters_select(actual, clusters, world, radius);
    return count == selected && memcmp(actual, expected, count * sizeof(size_t)) == 0;
}

static void test_light_moving_clusters(void)
{
    enum { ROW = 16, LAMPS = ROW * ROW, FRAMES = 32 };
    static light_t lights[LAMPS];
    light_clusters_t clusters;
    light_list_t list = {.lights = lights, .count = LAMPS};
    uint64_t tests = 0;
    for (size_t frame = 0; frame < FRAMES; ++frame) {
        for (size_t i = 0; i < LAMPS; ++i) {
            float phase = (float)i + (float)frame * 0.5f;
            float x = (float)(i % ROW) * 8 - 60 + 3 * sinf(phase);
            float z = (float)(i / ROW) * 8 - 60 + 3 * cosf(phase);
            lights[i] = (light_t){
                .type = i % 2 ? LIGHT_POINT : LIGHT_SPOT,
                .position = {x, (float)(i % 5), z}, .direction.y = -1, .outer_rad = 1,
                .range_m = 2 + (float)((i + frame) % 11)
            };
        }
        light_clusters_build(&clusters, list);
        test_check(clusters.indexed && light_list_is_valid(list), "256 moving lights indexed");
        for (size_t i = 0; i < LAMPS; ++i) {
            vec3_t center = vec_add(lights[i].position, vec_make(1, -1, 2));
            mat4_t world = mat_translate(center);
            world.m[1] = 0.75f;
            float radius = (float)(i % 7) * 0.5f;
            test_check(test_light_matches(&clusters, world, radius), "clustered moving lights");
        }
        tests += clusters.candidates;
    }
    /* Check work, independently of machine speed. */
    test_check(tests < FRAMES * LAMPS * LAMPS / 4, "reject most distant candidates");
}

static void test_light_cluster_limits(void)
{
    static light_t lights[LIGHT_CLUSTER_MAX + 1];
    light_list_t list = {.lights = lights, .count = LIGHT_CLUSTER_MAX};
    light_clusters_t clusters;
    for (size_t i = 0; i <= LIGHT_CLUSTER_MAX; ++i)
        lights[i] = (light_t){.position.x = i % 2 ? 16 : -16, .range_m = 1};
    /* Tangent spheres meet at x = 0, on the boundary between the two central slices. */
    for (size_t i = 0; i < LIGHT_CLUSTER_MAX; i += 25)
        lights[i].position.x = i % 2 ? 2 : -2;
    light_clusters_build(&clusters, list);
    test_check(test_light_matches(&clusters, mat_identity(), 1), "cross-word tangent tie order");
    test_check(test_light_matches(&clusters, mat_identity(), nextafterf(1, 0)), "just outside");
    test_check(test_light_matches(&clusters, mat_identity(), FLT_MAX), "span every slice");
    test_check(clusters.queries == 3, "one query per bound");
    lights[0].position.x = FLT_MAX;
    lights[0].range_m = FLT_MAX;
    lights[1].position.x = -FLT_MAX;
    lights[2].position.x = 1.5f;
    lights[2].range_m = 0.08578645f;
    light_clusters_build(&clusters, list);
    mat4_t world = mat_identity();
    world.m[1] = 1;
    world.m[MAT_ORDER] = -1;
    test_check(test_light_matches(&clusters, world, 1), "extreme and near-tangent ranges");
    lights[LIGHT_CLUSTER_MAX].position.x = 0;
    list.count++;
    light_clusters_build(&clusters, list);
    test_check(!clusters.indexed && test_light_matches(&clusters, world, 1), "overflow fallback");
    list.count = 1;
    light_clusters_build(&clusters, list);
    test_check(!clusters.indexed && test_light_matches(&clusters, world, 1), "small fallback");
    test_check(clusters.queries == 1 && clusters.candidates == 1, "linear work after rebuild");
    light_clusters_build(&clusters, (light_list_t){0});
    test_check(test_light_matches(&clusters, world, 1), "reset to empty");
}

static void test_light_tiles(void)
{
    static light_tiles_t tiles;
    mat_perspective_t lens = {.fov_y_rad = MAT_PI / 2, .near_m = 0.1f, .far_m = 512, .aspect = 1};
    mat4_t clip = mat_identity();
    test_check(mat_perspective(&clip, lens) == MAT_OK, "tile lens");
    light_t lamps[] = {
        {.position = {3, 3, -6}, .range_m = 0.1f},
        {.position = {-3, 3, -6}, .range_m = 0.1f},
        {.position = {48, 48, -96}, .range_m = 0.1f}
    };
    light_list_t list = {.lights = lamps, .count = 3};
    light_tiles_build(&tiles, list, clip);
    const float *near = tiles.rows[(4 * LIGHT_TILES_Y + 6) * LIGHT_TILES_X + 9];
    const float *far = tiles.rows[(8 * LIGHT_TILES_Y + 6) * LIGHT_TILES_X + 9];
    test_check(near[0] == 1 && near[1] == 0, "near tile excludes left and distant emitter");
    test_check(far[0] == 1 && far[1] == 2, "same screen tile in another depth band");
    light_tiles_build(&tiles, list, mat_mul(clip, mat_scale(vec_make(-1, 1, 1))));
    test_check(near[0] == 1 && near[1] == 1, "reflected camera uses reflected cells");
    test_check(far[0] == 0, "a reused atlas clears stale counts");
    test_light_edges(&tiles, clip);
    test_light_off_axis(&tiles, clip);
}

static void test_light_edges(light_tiles_t *tiles, mat4_t clip)
{
    static light_t lamps[LIGHT_TILES_FLOATS];
    for (size_t i = 0; i < LIGHT_TILES_FLOATS; ++i)
        lamps[i] = (light_t){.position = {0, 0, -1}, .range_m = 1.1f};
    light_list_t list = {.lights = lamps, .count = LIGHT_TILES_FLOATS - 1};
    light_tiles_build(tiles, list, clip);
    const float *row = tiles->rows[0];
    test_check(row[0] == LIGHT_TILES_FLOATS - 1, "eye-plane crossing includes edge of viewport");
    test_check(row[LIGHT_TILES_FLOATS - 1] == LIGHT_TILES_FLOATS - 2, "preserve input order");
    list.count++;
    light_tiles_build(tiles, list, clip);
    test_check(row[0] < 0, "overflow requests full per-fragment scan");
    lamps[0] = (light_t){.position = {0, 0, -2}, .range_m = 0.01f};
    list.count = 1;
    light_tiles_build(tiles, list, clip);
    test_check(row[0] == 0, "overflow marker resets between frames");
    test_check(tiles->rows[(2 * LIGHT_TILES_Y + 3) * LIGHT_TILES_X + 5][0] == 1,
               "left edge of near band");
    test_check(tiles->rows[(3 * LIGHT_TILES_Y + 4) * LIGHT_TILES_X + 6][0] == 1,
               "right edge of far band");
}

static void test_light_off_axis(light_tiles_t *tiles, mat4_t clip)
{
    assert(tiles);
    static const struct {
        float light_x;
        size_t tile_x;
        size_t slice;
        const char *name;
    } cases[] = {
        {.light_x = -4.5f, .tile_x = 1, .slice = 4, .name = "left lamp reaches inward"},
        {.light_x = 1, .tile_x = 10, .slice = 3, .name = "near side reaches right edge"},
        {.light_x = 4.5f, .tile_x = 10, .slice = 4, .name = "right lamp reaches inward"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        light_t lamp = {.position = {cases[i].light_x, 0, -4}, .range_m = 2};
        light_list_t list = {.lights = &lamp, .count = 1};
        light_tiles_build(tiles, list, clip);
        size_t row = (cases[i].slice * LIGHT_TILES_Y + 4) * LIGHT_TILES_X + cases[i].tile_x;
        test_check(tiles->rows[row][0] == 1, cases[i].name);
    }
}
