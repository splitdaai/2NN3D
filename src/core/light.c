/* light.c: punctual light attenuation and per-mesh selection. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "nn3d/light.h"

static const float LIGHT_HALF_PI = 1.570796327f;
static const float LIGHT_SMOOTH_SCALE = 3.0f;
static const float LIGHT_SMOOTH_SLOPE = 2.0f;

/* Stable partial sort. The caller owns the output array throughout selection. */
typedef struct {
    size_t *indices;
    double squared[LIGHTS_PER_DRAW];
    size_t used;
} light_selection_t;

typedef struct {
    vec3_t center;
    double radius;
} light_sphere_t;

typedef struct {
    const uint64_t *starts;
    const uint64_t *ends;
} light_span_t;

/* Expand only the broad phase by roundoff in the exact squared-distance test. */
static const double LIGHT_PADDING = 1.0 + 8.0 * DBL_EPSILON;

/* Place an axis endpoint into a grid slice, clamping outliers to the edge slices. */
static size_t light_slice(const light_axis_t *axis, double point);

/* Reset one axis for a new distribution of emitter centres. */
static void light_axis_init(light_axis_t *axis, double lo, double hi);

/* Mark the inclusive range endpoints of one emitter in the two mask tables. */
static void light_axis_add(light_axis_t *axis, size_t index, double center, double range);

/* Prefix and suffix unions turn the endpoint tables into interval-overlap queries. */
static void light_axis_finish(light_axis_t *axis);

/* Find emitters that start before the far edge and end after the near edge. */
static light_span_t light_span(const light_axis_t *axis, double center, double radius);

/* Index of the lowest set bit in a nonempty mask. */
static size_t light_first_bit(uint64_t word);

/* Share the exact sphere test and stable ordering with linear selection. */
static void light_consider(light_selection_t *selection, light_list_t list,
                           light_sphere_t sphere, size_t i);

/* True when all three components are finite. */
static bool light_is_finite(vec3_t v);

/* True for a strictly positive finite reach. */
static bool light_is_range_valid(float range_m);

/* A borrowed spotlight requires a nonzero axis and distinct cone cosines. */
static bool light_is_spot_valid(const light_t *light);

/* Check the borrowed array bounds without walking the entries again per mesh. */
static bool light_has_storage(light_list_t list);

/* Bounds the model's largest stretch, including shear from scaled parent nodes. */
static double light_stretch(mat4_t world);

/* Absolute row-sum bound on the Gram matrix of three basis vectors. */
static double light_gram_bound(vec3_t x, vec3_t y, vec3_t z);

/* Accumulate squared scales without overflowing or underflowing float products. */
static double light_dot(vec3_t a, vec3_t b);

/* Insert one touching emitter if it improves the nearest list. Preserve equal-distance ties. */
static void light_insert(light_selection_t *selection, size_t index, double squared);

bool light_is_valid(const light_t *light)
{
    if (light == NULL || !light_is_finite(light->position) || !light_is_finite(light->color))
        return false;
    vec3_t c = light->color;
    if (c.x < 0 || c.y < 0 || c.z < 0 || !isfinite(light->intensity) ||
        light->intensity < 0 || !light_is_range_valid(light->range_m))
        return false;
    /* The product is uploaded as floats. Validate before multiplying at that precision. */
    double scale = light->intensity;
    if (scale * c.x > FLT_MAX || scale * c.y > FLT_MAX || scale * c.z > FLT_MAX)
        return false;
    return light->type == LIGHT_POINT || (light->type == LIGHT_SPOT && light_is_spot_valid(light));
}

bool light_list_is_valid(light_list_t list)
{
    if (!light_has_storage(list))
        return false;
    for (size_t i = 0; i < list.count; i++) {
        if (!light_is_valid(&list.lights[i]))
            return false;
    }
    return true;
}

float light_attenuation(float distance_m, float range_m)
{
    if (!(distance_m >= 0) || !light_is_range_valid(range_m) || distance_m >= range_m)
        return 0;
    float ratio = distance_m / range_m;
    float square = ratio * ratio;
    float window = 1.0f - square * square;
    float distance = fmaxf(distance_m, (float)LIGHT_MIN_DISTANCE_M);
    /* Divide first to match the shader and avoid overflowing a finite squared distance. */
    float falloff = window / distance;
    return falloff * falloff;
}

float light_cone(const light_t *light, float cosine)
{
    if (light == NULL || !isfinite(cosine))
        return 0;
    if (light->type == LIGHT_POINT)
        return 1;
    float end = cosf(light->outer_rad);
    float t = vec_clampf((cosine - end) / (cosf(light->inner_rad) - end), 0, 1);
    return t * t * (LIGHT_SMOOTH_SCALE - LIGHT_SMOOTH_SLOPE * t);
}

size_t light_select(size_t *out_indices, light_list_t list, mat4_t world, float radius_m)
{
    if (out_indices == NULL || list.count == 0 || !light_has_storage(list) ||
        radius_m < 0 || !isfinite(radius_m))
        return 0;
    light_sphere_t sphere = {mat_translation(world), (double)radius_m * light_stretch(world)};
    light_selection_t selection = {.indices = out_indices};
    for (size_t i = 0; i < list.count; i++)
        light_consider(&selection, list, sphere, i);
    return selection.used;
}

void light_clusters_build(light_clusters_t *clusters, light_list_t list)
{
    assert(clusters);
    clusters->list = list;
    clusters->queries = 0;
    clusters->candidates = 0;
    clusters->indexed = list.lights && list.count >= LIGHT_CLUSTER_MIN &&
                        list.count <= LIGHT_CLUSTER_MAX;
    if (!clusters->indexed)
        return;
    vec3_t lo = list.lights[0].position;
    vec3_t hi = lo;
    for (size_t i = 1; i < list.count; i++) {
        vec3_t p = list.lights[i].position;
        lo = vec_make(fminf(lo.x, p.x), fminf(lo.y, p.y), fminf(lo.z, p.z));
        hi = vec_make(fmaxf(hi.x, p.x), fmaxf(hi.y, p.y), fmaxf(hi.z, p.z));
    }
    light_axis_init(&clusters->x, lo.x, hi.x);
    light_axis_init(&clusters->y, lo.y, hi.y);
    light_axis_init(&clusters->z, lo.z, hi.z);
    for (size_t i = 0; i < list.count; i++) {
        vec3_t p = list.lights[i].position;
        double range = (double)list.lights[i].range_m * LIGHT_PADDING;
        light_axis_add(&clusters->x, i, p.x, range);
        light_axis_add(&clusters->y, i, p.y, range);
        light_axis_add(&clusters->z, i, p.z, range);
    }
    light_axis_finish(&clusters->x);
    light_axis_finish(&clusters->y);
    light_axis_finish(&clusters->z);
}

size_t light_clusters_select(size_t *out_indices, light_clusters_t *clusters, mat4_t world,
                             float radius_m)
{
    if (!clusters || !out_indices || radius_m < 0 || !isfinite(radius_m))
        return 0;
    clusters->queries++;
    light_list_t list = clusters->list;
    if (!clusters->indexed) {
        if (light_has_storage(list))
            clusters->candidates += list.count;
        return light_select(out_indices, list, world, radius_m);
    }
    vec3_t p = mat_translation(world);
    light_sphere_t sphere = {p, (double)radius_m * light_stretch(world)};
    double radius = sphere.radius * LIGHT_PADDING;
    light_span_t x = light_span(&clusters->x, p.x, radius);
    light_span_t y = light_span(&clusters->y, p.y, radius);
    light_span_t z = light_span(&clusters->z, p.z, radius);
    light_selection_t selection = {.indices = out_indices};
    for (size_t i = 0; i < LIGHT_CLUSTER_WORDS; i++) {
        uint64_t bits = x.starts[i] & x.ends[i] & y.starts[i] & y.ends[i] &
                        z.starts[i] & z.ends[i];
        /* Consume each candidate once, in the input order used by light_select. */
        while (bits) {
            size_t index = i * LIGHT_CLUSTER_BITS + light_first_bit(bits);
            light_consider(&selection, list, sphere, index);
            clusters->candidates++;
            bits &= bits - 1;
        }
    }
    return selection.used;
}

static size_t light_slice(const light_axis_t *axis, double point)
{
    double cell = (point - axis->origin) * axis->scale;
    if (!(cell > 0))
        return 0;
    if (cell >= (double)LIGHT_CLUSTER_SLICES)
        return LIGHT_CLUSTER_SLICES - 1;
    return (size_t)cell;
}

static void light_axis_init(light_axis_t *axis, double lo, double hi)
{
    assert(axis);
    memset(axis, 0, sizeof(*axis));
    axis->origin = lo;
    /* A flat distribution occupies one slice. The other axes can still reject. */
    axis->scale = hi > lo ? (double)LIGHT_CLUSTER_SLICES / (hi - lo) : 0;
}

static void light_axis_add(light_axis_t *axis, size_t index, double center, double range)
{
    assert(axis && index < LIGHT_CLUSTER_MAX);
    size_t word = index / LIGHT_CLUSTER_BITS;
    uint64_t bit = UINT64_C(1) << (index % LIGHT_CLUSTER_BITS);
    axis->starts[light_slice(axis, center - range)][word] |= bit;
    axis->ends[light_slice(axis, center + range)][word] |= bit;
}

static void light_axis_finish(light_axis_t *axis)
{
    assert(axis);
    for (size_t i = 1; i < LIGHT_CLUSTER_SLICES; i++) {
        size_t j = LIGHT_CLUSTER_SLICES - 1 - i;
        for (size_t word = 0; word < LIGHT_CLUSTER_WORDS; word++) {
            axis->starts[i][word] |= axis->starts[i - 1][word];
            axis->ends[j][word] |= axis->ends[j + 1][word];
        }
    }
}

static light_span_t light_span(const light_axis_t *axis, double center, double radius)
{
    assert(axis);
    return (light_span_t){
        axis->starts[light_slice(axis, center + radius)],
        axis->ends[light_slice(axis, center - radius)]
    };
}

static size_t light_first_bit(uint64_t word)
{
    assert(word);
#if defined(__GNUC__) || defined(__clang__)
    return (size_t)__builtin_ctzll(word);
#else
    size_t bit = 0;
    while (!(word & 1)) {
        word >>= 1;
        bit++;
    }
    return bit;
#endif
}

static void light_consider(light_selection_t *selection, light_list_t list,
                           light_sphere_t sphere, size_t i)
{
    vec3_t p = list.lights[i].position;
    double x = (double)p.x - sphere.center.x;
    double y = (double)p.y - sphere.center.y;
    double z = (double)p.z - sphere.center.z;
    double squared = x * x + y * y + z * z;
    float range_m = list.lights[i].range_m;
    double reach = sphere.radius + range_m;
    if (squared <= reach * reach && light_is_range_valid(range_m))
        light_insert(selection, i, squared);
}

static bool light_is_finite(vec3_t v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool light_is_range_valid(float range_m)
{
    return range_m > 0 && isfinite(range_m);
}

static bool light_is_spot_valid(const light_t *light)
{
    assert(light && light->type == LIGHT_SPOT);
    vec3_t axis = light->direction;
    if (!light_is_finite(axis) || (axis.x == 0 && axis.y == 0 && axis.z == 0))
        return false;
    return light->inner_rad >= 0 && light->outer_rad <= LIGHT_HALF_PI &&
           light->inner_rad < light->outer_rad &&
           cosf(light->inner_rad) > cosf(light->outer_rad);
}

static bool light_has_storage(light_list_t list)
{
    return list.count == 0 || (list.lights != NULL && list.count <= SIZE_MAX / sizeof(light_t));
}

static double light_stretch(mat4_t world)
{
    /* M^T M and M M^T have the same largest eigenvalue. The column bound is tight
     * for rotation after scale, the row bound for a rotated child of a scaled parent.
     * Taking the smaller bound stays conservative for general shear. */
    vec3_t x = mat_right(world);
    vec3_t y = mat_up_axis(world);
    vec3_t z = mat_mul_dir(world, vec_make(0, 0, 1));
    double columns = light_gram_bound(x, y, z);
    double rows = light_gram_bound(vec_make(x.x, y.x, z.x), vec_make(x.y, y.y, z.y),
                                   vec_make(x.z, y.z, z.z));
    return sqrt(fmin(columns, rows));
}

static double light_gram_bound(vec3_t x, vec3_t y, vec3_t z)
{
    double xy = fabs(light_dot(x, y));
    double xz = fabs(light_dot(x, z));
    double yz = fabs(light_dot(y, z));
    double a = light_dot(x, x) + xy + xz;
    double b = light_dot(y, y) + xy + yz;
    double c = light_dot(z, z) + xz + yz;
    return fmax(a, fmax(b, c));
}

static double light_dot(vec3_t a, vec3_t b)
{
    return (double)a.x * b.x + (double)a.y * b.y + (double)a.z * b.z;
}

static void light_insert(light_selection_t *selection, size_t index, double squared)
{
    assert(selection != NULL && selection->indices != NULL);
    assert(selection->used <= LIGHTS_PER_DRAW);
    size_t slot = selection->used;
    while (slot > 0 && squared < selection->squared[slot - 1]) {
        if (slot < LIGHTS_PER_DRAW) {
            selection->squared[slot] = selection->squared[slot - 1];
            selection->indices[slot] = selection->indices[slot - 1];
        }
        slot--;
    }
    if (slot == LIGHTS_PER_DRAW)
        return;
    selection->squared[slot] = squared;
    selection->indices[slot] = index;
    if (selection->used < LIGHTS_PER_DRAW)
        selection->used++;
}
