/* light_tiles.c: bin punctual emitters into conservative screen and eye-depth ranges. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "light_tiles.h"

enum {
    LIGHT_TILES_Z_COLUMN = 2,
    LIGHT_TILES_W = MAT_ORDER - 1,
    LIGHT_TILES_CAPACITY = LIGHT_TILES_FLOATS - 1
};

/* Leave room for matrix and varying roundoff near cluster boundaries. */
static const double LIGHT_TILES_PAD = 32 * FLT_EPSILON;
static const double LIGHT_TILES_HALF = 0.5;

typedef struct {
    double low;
    double high;
} light_interval_t;

typedef struct {
    size_t first;
    size_t last;
} light_span_t;

typedef struct {
    light_span_t x, y, z;
} light_box_t;

/* Bound a validated point or spot using its complete range sphere. */
static light_box_t light_tiles_project(const light_t *light, mat4_t clip);

/* Visit every depth band within a projected sphere's inclusive bounds. */
static void light_tiles_add(light_tiles_t *tiles, light_box_t box, size_t index);

/* Add one emitter across all occupied screen rows of one depth slice. */
static void light_tiles_slice(light_tiles_t *tiles, light_box_t box, size_t z, size_t index);

/* Bound one homogeneous coordinate over the sphere, even for reflected cameras. */
static light_interval_t light_tiles_extent(const light_t *light, mat4_t clip, size_t row);

/* Bound one screen coordinate after division by positive eye depth. */
static light_span_t light_tiles_screen(light_interval_t axis, light_interval_t depth, size_t size);

/* Saturate off-screen samples to the end tiles before any integer conversion. */
static size_t light_tiles_clamp(double coordinate, size_t size);

/* The two outermost slices also include depths beyond the logarithmic range. */
static size_t light_tiles_depth(double meters);

/* Record emitters in input order until overflow makes the fragment scan all lights. */
static void light_tiles_append(float *row, size_t index);

void light_tiles_build(light_tiles_t *tiles, light_list_t list, mat4_t clip)
{
    assert(tiles && list.count <= LIGHT_CLUSTER_MAX);
    assert(list.lights || !list.count);
    for (size_t i = 0; i < LIGHT_TILES_COUNT; ++i)
        tiles->rows[i][0] = 0;
    for (size_t i = 0; i < list.count; ++i) {
        light_box_t box = light_tiles_project(&list.lights[i], clip);
        if (box.z.first <= box.z.last)
            light_tiles_add(tiles, box, i);
    }
}

static light_box_t light_tiles_project(const light_t *light, mat4_t clip)
{
    assert(light && light->range_m > 0);
    light_interval_t depth = light_tiles_extent(light, clip, LIGHT_TILES_W);
    light_interval_t x = light_tiles_extent(light, clip, 0);
    light_interval_t y = light_tiles_extent(light, clip, 1);
    if (depth.high <= 0 || x.low > depth.high || y.low > depth.high ||
        x.high < -depth.high || y.high < -depth.high)
        return (light_box_t){.z = {.first = 1, .last = 0}};
    return (light_box_t){
        .x = light_tiles_screen(x, depth, LIGHT_TILES_X),
        .y = light_tiles_screen(y, depth, LIGHT_TILES_Y),
        .z = {.first = light_tiles_depth(depth.low), .last = light_tiles_depth(depth.high)}
    };
}

static void light_tiles_add(light_tiles_t *tiles, light_box_t box, size_t index)
{
    assert(tiles && index < LIGHT_CLUSTER_MAX);
    assert(box.z.last < LIGHT_TILES_Z && box.y.last < LIGHT_TILES_Y);
    for (size_t z = box.z.first; z <= box.z.last; ++z)
        light_tiles_slice(tiles, box, z, index);
}

static void light_tiles_slice(light_tiles_t *tiles, light_box_t box, size_t z, size_t index)
{
    assert(tiles && box.x.last < LIGHT_TILES_X);
    assert(z < LIGHT_TILES_Z);
    for (size_t y = box.y.first; y <= box.y.last; ++y) {
        size_t base = (z * LIGHT_TILES_Y + y) * LIGHT_TILES_X;
        for (size_t x = box.x.first; x <= box.x.last; ++x)
            light_tiles_append(tiles->rows[base + x], index);
    }
}

static light_interval_t light_tiles_extent(const light_t *light, mat4_t clip, size_t row)
{
    assert(light && row < MAT_ORDER);
    const float *axis = clip.m + row;
    double x = axis[0];
    double y = axis[MAT_ORDER];
    double z = axis[LIGHT_TILES_Z_COLUMN * MAT_ORDER];
    double offset = axis[LIGHT_TILES_W * MAT_ORDER];
    vec3_t point = light->position;
    double center = x * point.x + y * point.y + z * point.z + offset;
    double radius = light->range_m * sqrt(x * x + y * y + z * z);
    double scale = fabs(x * point.x) + fabs(y * point.y) + fabs(z * point.z) + fabs(offset);
    radius += LIGHT_TILES_PAD * (1 + scale + radius);
    return (light_interval_t){.low = center - radius, .high = center + radius};
}

static light_span_t light_tiles_screen(light_interval_t axis, light_interval_t depth, size_t size)
{
    assert(size);
    /* A range crossing the eye plane may light any screen position. */
    if (!(depth.low > 0) || !isfinite(axis.low) || !isfinite(axis.high))
        return (light_span_t){.first = 0, .last = size - 1};
    double low = axis.low / (axis.low < 0 ? depth.low : depth.high);
    double high = axis.high / (axis.high > 0 ? depth.low : depth.high);
    double scale = LIGHT_TILES_HALF * (double)size;
    return (light_span_t){
        .first = light_tiles_clamp((low + 1 - LIGHT_TILES_PAD) * scale, size),
        .last = light_tiles_clamp((high + 1 + LIGHT_TILES_PAD) * scale, size)
    };
}

static size_t light_tiles_clamp(double coordinate, size_t size)
{
    assert(size);
    if (!(coordinate > 0))
        return 0;
    return coordinate < (double)size ? (size_t)coordinate : size - 1;
}

static size_t light_tiles_depth(double meters)
{
    if (!(meters > 0))
        return 0;
    return light_tiles_clamp(log2(meters) + LIGHT_TILES_ZERO, LIGHT_TILES_Z);
}

static void light_tiles_append(float *row, size_t index)
{
    assert(row && index < LIGHT_CLUSTER_MAX);
    if (row[0] < 0)
        return;
    size_t count = (size_t)row[0];
    assert(count <= LIGHT_TILES_CAPACITY);
    if (count == LIGHT_TILES_CAPACITY) {
        row[0] = -1;
        return;
    }
    row[1 + count] = (float)index;
    row[0] = (float)(count + 1);
}
