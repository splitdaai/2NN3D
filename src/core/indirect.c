/* indirect.c: one-bounce diffuse lighting on a small world-space grid. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <string.h>

#include "nn3d/indirect.h"

_Static_assert(INDIRECT_GRID_SIDE == 3, "probe offsets and shader fade assume a 3x3x3 grid");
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

/* Validate resolved geometry plus source limits before touching either snapshot. */
static bool indirect_source_valid(const indirect_source_t *source);

/* Mix only active lighting fields. The grid origin and spacing have a separate cut test. */
static uint64_t indirect_source_key(const indirect_source_t *source);

/* Copy the validated source with normalized lighting axes into a fresh sweep. */
static void indirect_begin(indirect_probes_t *probes, const indirect_source_t *source,
                           uint64_t key);

/* Integrate a contiguous span into zeroed rows of a caller-owned field. */
static void indirect_project(indirect_field_t *field, const indirect_source_t *source,
                             size_t first, size_t count);

/* Offset from grid centre in probe spacings, X varying fastest. */
static vec3_t indirect_offset(size_t probe);

/* Sample a unit sphere with equal-area latitude bands and a golden-angle turn. */
static vec3_t indirect_direction(size_t ray);

/* Shade the first opaque hit of a unit ray, or return black on a miss. */
static vec3_t indirect_trace(const indirect_source_t *source, vec3_t origin, vec3_t dir);

/* Shade a proxy hit using the same point and spot falloff as direct mesh lighting. */
static vec3_t indirect_shade(const indirect_source_t *source, const indirect_sphere_t *surface,
                             vec3_t hit, vec3_t normal);

/* Return linear incident light from one validated, unoccluded local emitter. */
static vec3_t indirect_incident(const light_t *lamp, vec3_t hit, vec3_t normal);

/* Add one directional sample to three rows of irradiance coefficients. */
static void indirect_accumulate(float *rows, vec3_t dir, vec3_t light);

/* Mix one normalized float bit pattern, folding both signs of zero together. */
static uint64_t indirect_mix(uint64_t key, float value);

/* Mix components in declaration order without C padding. */
static uint64_t indirect_mix_vec(uint64_t key, vec3_t v);

indirect_status_t indirect_resolve(const indirect_t *input, const scene_t *scene, indirect_t *out)
{
    if (!input || !scene || !out || !indirect_is_valid(input))
        return INDIRECT_ERR_ARG;
    indirect_t world = *input;
    world.scene.count = 0;
    for (size_t i = 0; i < input->scene.count; ++i) {
        indirect_sphere_t sphere = input->scene.spheres[i];
        if (sphere.attached) {
            size_t slot = NN_NONE;
            if (scene_resolve_ref(scene, &slot, sphere.node) != SCENE_OK)
                continue;
            sphere.center = mat_mul_point(scene->nodes[slot].world, sphere.center);
            if (!indirect_geometry(sphere.center, sphere.radius_m))
                return INDIRECT_ERR_ARG;
            sphere.attached = false;
            sphere.node = NN_REF_NONE;
        }
        world.scene.spheres[world.scene.count++] = sphere;
    }
    *out = world;
    return INDIRECT_OK;
}

indirect_status_t indirect_bake(indirect_field_t *out, const indirect_scene_t *scene,
                                indirect_bake_t config)
{
    if (!out || !scene)
        return INDIRECT_ERR_ARG;
    indirect_source_t source = {.grid = config, .scene = *scene};
    if (!indirect_source_valid(&source))
        return INDIRECT_ERR_ARG;
    source.grid.light_dir = vec_normalize(config.light_dir);
    *out = (indirect_field_t){.center = config.center, .spacing_m = config.spacing_m};
    indirect_project(out, &source, 0, INDIRECT_PROBES);
    return INDIRECT_OK;
}

indirect_status_t indirect_refresh(indirect_probes_t *probes, const indirect_source_t *source,
                                   size_t budget)
{
    if (!probes || !source || !indirect_source_valid(source) ||
        probes->next_probe >= INDIRECT_PROBES)
        return INDIRECT_ERR_ARG;
    if (!budget)
        return INDIRECT_OK;
    const indirect_bake_t *grid = &source->grid;
    if (grid->spacing_m != probes->pending.spacing_m ||
        !vec_near(grid->center, probes->pending.center, 0))
        *probes = (indirect_probes_t){0};
    if (!probes->next_probe) {
        uint64_t key = indirect_source_key(source);
        if (key == probes->key)
            return INDIRECT_OK;
        indirect_begin(probes, source, key);
    }
    size_t left = INDIRECT_PROBES - probes->next_probe;
    size_t count = budget < left ? budget : left;
    indirect_project(&probes->pending, &probes->source, probes->next_probe, count);
    probes->next_probe += count;
    if (probes->next_probe == INDIRECT_PROBES) {
        probes->field = probes->pending;
        probes->next_probe = 0;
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

static bool indirect_source_valid(const indirect_source_t *source)
{
    assert(source);
    const indirect_bake_t *grid = &source->grid;
    if (!indirect_geometry(grid->center, grid->spacing_m) ||
        !indirect_in_range(grid->sun, 0, INDIRECT_MAX_LIGHT) ||
        !indirect_in_range(grid->light_dir, -INDIRECT_MAX_SIZE_M, INDIRECT_MAX_SIZE_M) ||
        !indirect_scene_valid(&source->scene) || source->light_count > INDIRECT_MAX_LIGHTS)
        return false;
    for (size_t i = 0; i < source->scene.count; ++i) {
        if (source->scene.spheres[i].attached)
            return false;
    }
    for (size_t i = 0; i < source->light_count; ++i) {
        const light_t *lamp = &source->lights[i];
        if (!light_is_valid(lamp) || lamp->intensity > INDIRECT_MAX_LIGHT ||
            !indirect_in_range(lamp->color, 0, INDIRECT_MAX_LIGHT) ||
            !indirect_in_range(lamp->position, -INDIRECT_MAX_SIZE_M, INDIRECT_MAX_SIZE_M))
            return false;
    }
    return true;
}

static uint64_t indirect_source_key(const indirect_source_t *source)
{
    assert(source);
    indirect_t proxy = {.live = 1, .scene = source->scene};
    uint64_t key = indirect_mix_vec(indirect_revision(&proxy), source->grid.sun);
    key = indirect_mix_vec(key, source->grid.light_dir);
    key = indirect_mix(key, (float)source->light_count);
    for (size_t i = 0; i < source->light_count; ++i) {
        const light_t *lamp = &source->lights[i];
        key = indirect_mix(key, (float)lamp->type);
        key = indirect_mix_vec(key, lamp->position);
        key = indirect_mix_vec(key, lamp->color);
        key = indirect_mix(key, lamp->intensity);
        key = indirect_mix(key, lamp->range_m);
        if (lamp->type == LIGHT_SPOT) {
            key = indirect_mix_vec(key, lamp->direction);
            key = indirect_mix(key, lamp->inner_rad);
            key = indirect_mix(key, lamp->outer_rad);
        }
    }
    return key ? key : 1;
}

static void indirect_begin(indirect_probes_t *probes, const indirect_source_t *source,
                           uint64_t key)
{
    assert(probes && source);
    assert(probes->next_probe == 0 && key != 0);
    probes->key = key;
    probes->source = *source;
    probes->source.grid.light_dir = vec_normalize(source->grid.light_dir);
    probes->pending = (indirect_field_t){
        .center = source->grid.center, .spacing_m = source->grid.spacing_m
    };
    for (size_t i = 0; i < source->light_count; ++i) {
        light_t *lamp = &probes->source.lights[i];
        if (lamp->type == LIGHT_SPOT) {
            vec3_t d = lamp->direction;
            double length = hypot(hypot(d.x, d.y), d.z);
            lamp->direction = vec_make((float)(d.x / length), (float)(d.y / length),
                                       (float)(d.z / length));
        }
    }
}

static void indirect_project(indirect_field_t *field, const indirect_source_t *source,
                             size_t first, size_t count)
{
    assert(field && source);
    assert(first < INDIRECT_PROBES && count <= INDIRECT_PROBES - first);
    for (size_t ray = 0; ray < INDIRECT_RAYS; ++ray) {
        vec3_t dir = indirect_direction(ray);
        for (size_t probe = first; probe < first + count; ++probe) {
            vec3_t delta = vec_scale(indirect_offset(probe), field->spacing_m);
            vec3_t origin = vec_add(field->center, delta);
            vec3_t light = indirect_trace(source, origin, dir);
            size_t base = probe * INDIRECT_CHANNELS * INDIRECT_TERMS;
            indirect_accumulate(field->coefficients + base, dir, light);
        }
    }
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

static vec3_t indirect_trace(const indirect_source_t *source, vec3_t origin, vec3_t dir)
{
    assert(source);
    const indirect_scene_t *scene = &source->scene;
    float nearest = FLT_MAX;
    const indirect_sphere_t *surface = NULL;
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
        surface = s;
    }
    if (!surface)
        return vec_zero();
    vec3_t offset = vec_scale(dir, nearest);
    vec3_t normal = vec_normalize(vec_sub(offset, vec_sub(surface->center, origin)));
    return indirect_shade(source, surface, vec_add(origin, offset), normal);
}

static vec3_t indirect_shade(const indirect_source_t *source, const indirect_sphere_t *surface,
                             vec3_t hit, vec3_t normal)
{
    assert(source && surface);
    vec3_t tint = surface->albedo;
    vec3_t sun = source->grid.sun;
    float cosine = fmaxf(0, -vec_dot(normal, source->grid.light_dir));
    vec3_t diffuse = vec_make(tint.x * sun.x, tint.y * sun.y, tint.z * sun.z);
    vec3_t light = vec_add(surface->emission, vec_scale(diffuse, cosine));
    for (size_t i = 0; i < source->light_count; ++i) {
        vec3_t local = indirect_incident(&source->lights[i], hit, normal);
        vec3_t bounce = vec_make(tint.x * local.x, tint.y * local.y, tint.z * local.z);
        light = vec_add(light, bounce);
    }
    return light;
}

static vec3_t indirect_incident(const light_t *lamp, vec3_t hit, vec3_t normal)
{
    assert(lamp);
    vec3_t delta = vec_sub(lamp->position, hit);
    float distance = vec_length(delta);
    if (distance >= lamp->range_m)
        return vec_zero();
    vec3_t incoming = distance > 0 ? vec_scale(delta, 1 / distance) : normal;
    float cosine = fmaxf(0, vec_dot(normal, incoming));
    float cone = 1;
    if (lamp->type == LIGHT_SPOT)
        cone = light_cone(lamp, -vec_dot(lamp->direction, incoming));
    float weight = cosine * cone * light_attenuation(distance, lamp->range_m);
    return vec_scale(lamp->color, weight * lamp->intensity);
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
