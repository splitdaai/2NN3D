/* indirect.c: one-bounce diffuse lighting on a small world-space grid. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <string.h>

#include "nn3d/indirect.h"

enum { INDIRECT_RAYS = 512 };
static const float INDIRECT_GOLDEN_ANGLE = 2.39996323f;
static const float INDIRECT_DIAMETER = 2;
static const float INDIRECT_MIN_SIZE_M = 0.01f;
static const float INDIRECT_MAX_SIZE_M = 1000000;
static const float INDIRECT_MAX_LIGHT = 65504;
/* L = mean(L) + 3 mean(L*w) dot n. Cosine convolution scales the latter by 2/3. */
static const float INDIRECT_FIRST_ORDER = 2;
static const uint64_t INDIRECT_SEED = UINT64_C(14695981039346656037);
static const uint64_t INDIRECT_MULTIPLIER = UINT64_C(1099511628211);

/* Require finite components in a closed interval. */
static bool indirect_in_range(vec3_t v, float low, float high);

/* Bound the coordinates and scales used in squared distance calculations. */
static bool indirect_geometry(vec3_t center, float size);

/* Check only the populated prefix of the proxy array. */
static bool indirect_scene_valid(const indirect_scene_t *scene);

/* Offset from grid centre in probe spacings, X varying fastest. */
static vec3_t indirect_offset(size_t probe);

/* Sample a unit sphere with equal-area latitude bands and a golden-angle turn. */
static vec3_t indirect_direction(size_t ray);

/* Shade the first opaque hit of a unit ray, or return black on a miss. */
static vec3_t indirect_trace(const indirect_scene_t *scene, const indirect_bake_t *config,
                             vec3_t origin, vec3_t dir);

/* Add one directional sample to three rows of irradiance coefficients. */
static void indirect_accumulate(float *rows, vec3_t dir, vec3_t light);

/* Mix one normalized float bit pattern, folding both signs of zero together. */
static uint64_t indirect_mix(uint64_t key, float value);

/* Mix components in declaration order without C padding. */
static uint64_t indirect_mix_vec(uint64_t key, vec3_t v);

indirect_status_t indirect_bake(indirect_field_t *out, const indirect_scene_t *scene,
                                indirect_bake_t config)
{
    if (!out || !scene || !indirect_scene_valid(scene) ||
        !indirect_geometry(config.center, config.spacing_m) ||
        !indirect_in_range(config.sun, 0, INDIRECT_MAX_LIGHT) ||
        !indirect_in_range(config.light_dir, -INDIRECT_MAX_SIZE_M, INDIRECT_MAX_SIZE_M))
        return INDIRECT_ERR_ARG;
    config.light_dir = vec_normalize(config.light_dir);
    *out = (indirect_field_t){.center = config.center, .spacing_m = config.spacing_m};
    for (size_t ray = 0; ray < INDIRECT_RAYS; ++ray) {
        vec3_t dir = indirect_direction(ray);
        for (size_t probe = 0; probe < INDIRECT_PROBES; ++probe) {
            vec3_t delta = vec_scale(indirect_offset(probe), config.spacing_m);
            vec3_t origin = vec_add(config.center, delta);
            vec3_t light = indirect_trace(scene, &config, origin, dir);
            size_t base = probe * INDIRECT_CHANNELS * INDIRECT_TERMS;
            indirect_accumulate(out->coefficients + base, dir, light);
        }
    }
    return INDIRECT_OK;
}

bool indirect_is_valid(const indirect_t *indirect)
{
    if (!indirect)
        return true;
    vec3_t gains = vec_make(indirect->baked, indirect->live, indirect->reflection);
    if (!indirect_in_range(gains, 0, 1) || !indirect_scene_valid(&indirect->scene))
        return false;
    if (indirect->baked == 0)
        return true;
    const indirect_field_t *field = indirect->field;
    if (!field || !indirect_geometry(field->center, field->spacing_m))
        return false;
    for (size_t i = 0; i < INDIRECT_COEFFICIENTS; ++i) {
        if (!isfinite(field->coefficients[i]))
            return false;
    }
    return true;
}

uint64_t indirect_revision(const indirect_t *indirect)
{
    if (!indirect || !indirect_is_valid(indirect) ||
        (indirect->baked == 0 && indirect->live == 0 && indirect->reflection == 0))
        return 0;
    vec3_t gains = vec_make(indirect->baked, indirect->live, indirect->reflection);
    uint64_t key = indirect_mix_vec(INDIRECT_SEED, gains);
    if (indirect->baked > 0) {
        const indirect_field_t *field = indirect->field;
        key = indirect_mix_vec(key, field->center);
        key = indirect_mix(key, field->spacing_m);
        for (size_t i = 0; i < INDIRECT_COEFFICIENTS; ++i)
            key = indirect_mix(key, field->coefficients[i]);
    }
    if (indirect->live > 0 || indirect->reflection > 0) {
        key = indirect_mix(key, (float)indirect->scene.count);
        for (size_t i = 0; i < indirect->scene.count; ++i) {
            const indirect_sphere_t *s = &indirect->scene.spheres[i];
            key = indirect_mix_vec(key, s->center);
            key = indirect_mix(key, s->radius_m);
            key = indirect_mix_vec(key, s->albedo);
            key = indirect_mix_vec(key, s->emission);
        }
    }
    return key ? key : 1;
}

static bool indirect_in_range(vec3_t v, float low, float high)
{
    return v.x >= low && v.x <= high && v.y >= low && v.y <= high &&
           v.z >= low && v.z <= high;
}

static bool indirect_geometry(vec3_t center, float size)
{
    return indirect_in_range(center, -INDIRECT_MAX_SIZE_M, INDIRECT_MAX_SIZE_M) &&
           size >= INDIRECT_MIN_SIZE_M && size <= INDIRECT_MAX_SIZE_M;
}

static bool indirect_scene_valid(const indirect_scene_t *scene)
{
    if (scene->count > INDIRECT_MAX_SPHERES)
        return false;
    for (size_t i = 0; i < scene->count; ++i) {
        const indirect_sphere_t *s = &scene->spheres[i];
        if (!indirect_geometry(s->center, s->radius_m) ||
            !indirect_in_range(s->albedo, 0, 1) ||
            !indirect_in_range(s->emission, 0, INDIRECT_MAX_LIGHT))
            return false;
    }
    return true;
}

static vec3_t indirect_offset(size_t probe)
{
    const size_t side = INDIRECT_GRID_SIDE;
    return vec_make((float)(probe % side) - 1, (float)(probe / side % side) - 1,
                    (float)(probe / (side * side)) - 1);
}

static vec3_t indirect_direction(size_t ray)
{
    float y = 1 - (INDIRECT_DIAMETER * (float)ray + 1) / (float)INDIRECT_RAYS;
    float radius = sqrtf(1 - y * y);
    float angle = (float)ray * INDIRECT_GOLDEN_ANGLE;
    return vec_make(radius * cosf(angle), y, radius * sinf(angle));
}

static vec3_t indirect_trace(const indirect_scene_t *scene, const indirect_bake_t *config,
                             vec3_t origin, vec3_t dir)
{
    float nearest = FLT_MAX;
    vec3_t result = vec_zero();
    for (size_t i = 0; i < scene->count; ++i) {
        const indirect_sphere_t *s = &scene->spheres[i];
        vec3_t delta = vec_sub(s->center, origin);
        float along = vec_dot(delta, dir);
        vec3_t radial = vec_sub(delta, vec_scale(dir, along));
        float square = s->radius_m * s->radius_m - vec_dot(radial, radial);
        if (square < 0)
            continue;
        float half = sqrtf(square);
        float t = along > half ? along - half : along + half;
        if (t <= 0 || t >= nearest)
            continue;
        nearest = t;
        vec3_t normal = vec_normalize(vec_sub(vec_scale(dir, t), delta));
        float cosine = fmaxf(0, -vec_dot(normal, config->light_dir));
        vec3_t reflected = vec_make(s->albedo.x * config->sun.x, s->albedo.y * config->sun.y,
                                    s->albedo.z * config->sun.z);
        result = vec_add(s->emission, vec_scale(reflected, cosine));
    }
    return result;
}

static void indirect_accumulate(float *rows, vec3_t dir, vec3_t light)
{
    assert(rows != NULL);
    float rgb[] = {light.x, light.y, light.z};
    vec3_t first = vec_scale(dir, INDIRECT_FIRST_ORDER);
    float basis[] = {1, first.x, first.y, first.z};
    for (size_t channel = 0; channel < INDIRECT_CHANNELS; ++channel) {
        float sample = rgb[channel] / (float)INDIRECT_RAYS;
        for (size_t i = 0; i < INDIRECT_TERMS; ++i)
            rows[channel * INDIRECT_TERMS + i] += sample * basis[i];
    }
}

static uint64_t indirect_mix(uint64_t key, float value)
{
    uint32_t bits = 0;
    _Static_assert(sizeof(bits) == sizeof(value), "expected 32-bit float");
    if (value != 0)
        memcpy(&bits, &value, sizeof(bits));
    return (key ^ bits) * INDIRECT_MULTIPLIER;
}

static uint64_t indirect_mix_vec(uint64_t key, vec3_t v)
{
    return indirect_mix(indirect_mix(indirect_mix(key, v.x), v.y), v.z);
}
