/* physics_ray.c: read-only segment and sphere queries against occupied bodies. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "physics_ray.h"

static const double PHYSICS_SPHERE_MISS = -1;
static const double PHYSICS_TRAVEL_GUARD = 1 + 4 * DBL_EPSILON;
static const double PHYSICS_DISCRIMINANT_ERROR = 8 * DBL_EPSILON;

typedef struct {
    double enter;
    double leave;
    vec3_t normal;
} physics_interval_t;

/* Retain double precision when subtracting a translated centre from the ray start. */
typedef struct {
    double x;
    double y;
    double z;
} physics_offset_t;

typedef struct {
    double start;
    double delta;
    double half;
} physics_slab_t;

/* Compare candidates without rounding their entry fractions to float. */
typedef struct {
    physics_ray_t ray;
    physics_segment_hit_t hit;
    double closest;
} physics_cast_t;

/* Keep the caller's overlap buffer intact until all live node references resolve. */
typedef struct {
    size_t slots[PHYSICS_MAX_BODIES];
    size_t count;
} physics_matches_t;

/* The caller may probe the total with a null, zero-capacity output buffer. */
static bool physics_is_valid_overlap(const physics_overlaps_t *out,
                                      const physics_world_t *world, physics_sphere_t sphere);

/* Gather intersecting slots in world order before publishing any references. */
static physics_status_t physics_collect_matches(physics_matches_t *matches,
                                                const physics_world_t *world,
                                                physics_sphere_t sphere);

/* Publish the available prefix and return the full count even on truncation. */
static physics_status_t physics_publish_matches(physics_overlaps_t *out,
                                                const physics_world_t *world,
                                                const physics_matches_t *matches);

/* Share hit selection between simulation and presentation poses. */
static physics_status_t physics_hit_at(physics_segment_hit_t *out, const physics_world_t *world,
                                       const scene_t *poses, physics_ray_t ray);

/* Validate the output, pose source and finite geometry before traversing slots. */
static bool physics_is_valid_cast(const physics_segment_hit_t *out, const physics_world_t *world,
                                  const scene_t *poses, physics_ray_t ray);

/* Visit the eligible bodies, retaining a single closest hit. */
static physics_status_t physics_find_closest(physics_cast_t *cast,
                                             const physics_world_t *world, const scene_t *poses);

/* Publish the selected hit or the endpoint fraction and an empty reference. */
static void physics_publish_hit(physics_segment_hit_t *out, const physics_cast_t *cast);

/* Reject nonfinite query positions and directions. */
static bool physics_is_finite(vec3_t v);

/* Resolve a live root before testing its position, even if an earlier body already hit. */
static physics_status_t physics_consider(physics_cast_t *cast, const scene_t *poses,
                                         const physics_body_t *body, size_t slot);

/* Normalize even a short direction or return up when there is no direction. */
static vec3_t physics_unit(double x, double y, double z);

/* Clip an entry/exit interval to one box slab and record the latest entry face. */
static bool physics_clip(physics_interval_t *interval, physics_slab_t slab, vec3_t axis);

/* Find the first intersection in [0,1]. The caller initializes the interval. */
static bool physics_find_hit(physics_interval_t *interval, physics_ray_t ray,
                             const physics_body_t *body, vec3_t center);

/* Sphere entry from a relative start. A negative fraction or one past the end is a miss. */
static double physics_sphere_entry(physics_offset_t start, vec3_t delta, double radius);

/* Re-evaluate a grazing or endpoint intersection with the nearest point on the segment. */
static double physics_nearest_gap(physics_offset_t start, vec3_t delta, double t, double squared);

/* Include tangencies to a sphere or a box, including its edges and corners. */
static bool physics_touches(physics_sphere_t sphere, const physics_body_t *body, vec3_t center);

physics_status_t physics_cast_segment(float *out_fraction, const physics_world_t *world,
                                      physics_ray_t ray)
{
    if (world == NULL)
        return PHYSICS_ERR_ARG;
    return physics_cast_segment_at(out_fraction, world, world->scene, ray);
}

physics_status_t physics_cast_segment_hit(physics_segment_hit_t *out, const physics_world_t *world,
                                          physics_ray_t ray)
{
    if (world == NULL)
        return PHYSICS_ERR_ARG;
    return physics_hit_at(out, world, world->scene, ray);
}

physics_status_t physics_overlap_sphere(physics_overlaps_t *out, const physics_world_t *world,
                                        physics_sphere_t sphere)
{
    if (!physics_is_valid_overlap(out, world, sphere))
        return PHYSICS_ERR_ARG;
    physics_matches_t matches = {0};
    physics_status_t status = physics_collect_matches(&matches, world, sphere);
    if (status != PHYSICS_OK)
        return status;
    return physics_publish_matches(out, world, &matches);
}

physics_status_t physics_cast_segment_at(float *out_fraction, const physics_world_t *world,
                                         const scene_t *poses, physics_ray_t ray)
{
    if (out_fraction == NULL)
        return PHYSICS_ERR_ARG;
    physics_segment_hit_t hit = {0};
    physics_status_t status = physics_hit_at(&hit, world, poses, ray);
    if (status == PHYSICS_OK)
        *out_fraction = hit.fraction;
    return status;
}

static bool physics_is_valid_overlap(const physics_overlaps_t *out,
                                      const physics_world_t *world, physics_sphere_t sphere)
{
    if (!out || (!out->bodies && out->capacity != 0))
        return false;
    if (!world || !world->scene || world->count > PHYSICS_MAX_BODIES)
        return false;
    return physics_is_finite(sphere.center) && isfinite(sphere.radius_m) && sphere.radius_m >= 0;
}

static physics_status_t physics_collect_matches(physics_matches_t *matches,
                                                const physics_world_t *world,
                                                physics_sphere_t sphere)
{
    assert(matches != NULL && matches->count == 0);
    assert(world != NULL && world->scene != NULL && world->count <= PHYSICS_MAX_BODIES);
    const scene_t *scene = world->scene;
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied)
            continue;
        size_t node = NN_NONE;
        if (scene_resolve_ref(scene, &node, body->node) != SCENE_OK)
            return PHYSICS_ERR_SCENE;
        if (node != sphere.ignore_node &&
            physics_touches(sphere, body, mat_translation(scene->nodes[node].world)))
            matches->slots[matches->count++] = i;
    }
    return PHYSICS_OK;
}

static physics_status_t physics_publish_matches(physics_overlaps_t *out,
                                                const physics_world_t *world,
                                                const physics_matches_t *matches)
{
    assert(out != NULL && (out->bodies != NULL || out->capacity == 0));
    assert(world != NULL && matches != NULL && matches->count <= world->count);
    for (size_t i = 0; i < matches->count && i < out->capacity; i++) {
        size_t slot = matches->slots[i];
        out->bodies[i] = (nn_ref_t){.slot = slot, .generation = world->bodies[slot].generation};
    }
    out->count = matches->count;
    return out->count > out->capacity ? PHYSICS_ERR_FULL : PHYSICS_OK;
}

static physics_status_t physics_hit_at(physics_segment_hit_t *out, const physics_world_t *world,
                                       const scene_t *poses, physics_ray_t ray)
{
    if (!physics_is_valid_cast(out, world, poses, ray))
        return PHYSICS_ERR_ARG;
    physics_cast_t cast = {
        .ray = ray, .hit = {.body = NN_REF_NONE, .fraction = 1}, .closest = 1
    };
    physics_status_t status = physics_find_closest(&cast, world, poses);
    if (status == PHYSICS_OK)
        physics_publish_hit(out, &cast);
    return status;
}

static bool physics_is_valid_cast(const physics_segment_hit_t *out, const physics_world_t *world,
                                  const scene_t *poses, physics_ray_t ray)
{
    if (!out || !world || !poses || world->count > PHYSICS_MAX_BODIES)
        return false;
    return physics_is_finite(ray.start) && physics_is_finite(ray.delta) &&
           isfinite(ray.clearance_m) && ray.clearance_m >= 0;
}

static physics_status_t physics_find_closest(physics_cast_t *cast,
                                             const physics_world_t *world, const scene_t *poses)
{
    assert(cast != NULL && world != NULL && poses != NULL);
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied || (cast->ray.ignore_triggers && body->trigger))
            continue;
        physics_status_t status = physics_consider(cast, poses, body, i);
        if (status != PHYSICS_OK)
            return status;
    }
    return PHYSICS_OK;
}

static void physics_publish_hit(physics_segment_hit_t *out, const physics_cast_t *cast)
{
    assert(out != NULL && cast != NULL && cast->closest >= 0 && cast->closest <= 1);
    *out = cast->hit;
    if (nn_ref_is_none(out->body))
        return;
    double t = cast->closest;
    physics_ray_t ray = cast->ray;
    if (t == 0)
        out->normal = physics_unit(-ray.delta.x, -ray.delta.y, -ray.delta.z);
    out->fraction = (float)t;
    out->point = vec_make((float)(ray.start.x + t * ray.delta.x),
                          (float)(ray.start.y + t * ray.delta.y),
                          (float)(ray.start.z + t * ray.delta.z));
}

static bool physics_is_finite(vec3_t v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static physics_status_t physics_consider(physics_cast_t *cast, const scene_t *poses,
                                         const physics_body_t *body, size_t slot)
{
    assert(cast != NULL && poses != NULL && body->occupied);
    size_t node = NN_NONE;
    if (scene_resolve_ref(poses, &node, body->node) != SCENE_OK)
        return PHYSICS_ERR_SCENE;
    if (node == cast->ray.ignore_node)
        return PHYSICS_OK;
    vec3_t center = mat_translation(poses->nodes[node].world);
    physics_interval_t interval = {.leave = 1};
    if (!physics_find_hit(&interval, cast->ray, body, center))
        return PHYSICS_OK;
    if (interval.enter >= cast->closest && !nn_ref_is_none(cast->hit.body))
        return PHYSICS_OK;
    cast->closest = interval.enter;
    cast->hit.body = (nn_ref_t){.slot = slot, .generation = body->generation};
    cast->hit.normal = interval.normal;
    return PHYSICS_OK;
}

static vec3_t physics_unit(double x, double y, double z)
{
    double length = sqrt(x * x + y * y + z * z);
    if (length == 0)
        return vec_up();
    return vec_make((float)(x / length), (float)(y / length), (float)(z / length));
}

static bool physics_clip(physics_interval_t *interval, physics_slab_t slab, vec3_t axis)
{
    assert(interval != NULL);
    if (slab.delta == 0)
        return fabs(slab.start) <= slab.half;
    double a = (-slab.half - slab.start) / slab.delta;
    double b = (slab.half - slab.start) / slab.delta;
    double enter = fmin(a, b);
    if (enter > interval->enter) {
        interval->enter = enter;
        interval->normal = slab.delta > 0 ? vec_scale(axis, -1) : axis;
    }
    interval->leave = fmin(interval->leave, fmax(a, b));
    return interval->enter <= interval->leave;
}

static bool physics_find_hit(physics_interval_t *interval, physics_ray_t ray,
                             const physics_body_t *body, vec3_t center)
{
    assert(interval != NULL && body != NULL && body->occupied);
    double x = (double)ray.start.x - center.x;
    double y = (double)ray.start.y - center.y;
    double z = (double)ray.start.z - center.z;
    double dx = ray.delta.x;
    double dy = ray.delta.y;
    double dz = ray.delta.z;
    double padding = ray.clearance_m;
    /* The projected travel must reach every padded slab. Allow for rounding the
     * relative start and both sums so borderline casts reach the exact test. */
    vec3_t half = body->half_m;
    if (body->shape != PHYSICS_SHAPE_AABB)
        half = vec_make(body->radius_m, body->radius_m, body->radius_m);
    if (fabs(x) > PHYSICS_TRAVEL_GUARD * (half.x + padding + fabs(dx)) ||
        fabs(y) > PHYSICS_TRAVEL_GUARD * (half.y + padding + fabs(dy)) ||
        fabs(z) > PHYSICS_TRAVEL_GUARD * (half.z + padding + fabs(dz)))
        return false;
    if (body->shape == PHYSICS_SHAPE_AABB) {
        physics_slab_t a = {.start = x, .delta = dx, .half = half.x + padding};
        physics_slab_t b = {.start = y, .delta = dy, .half = half.y + padding};
        physics_slab_t c = {.start = z, .delta = dz, .half = half.z + padding};
        return physics_clip(interval, a, (vec3_t){.x = 1}) &&
               physics_clip(interval, b, (vec3_t){.y = 1}) &&
               physics_clip(interval, c, (vec3_t){.z = 1});
    }
    physics_offset_t start = {.x = x, .y = y, .z = z};
    double radius = body->radius_m + padding;
    double t = physics_sphere_entry(start, ray.delta, radius);
    if (t < 0 || t > 1)
        return false;
    interval->enter = t;
    if (t > 0)
        interval->normal = radius == 0 ? physics_unit(-dx, -dy, -dz)
                                       : physics_unit(x + t * dx, y + t * dy, z + t * dz);
    return true;
}

static double physics_sphere_entry(physics_offset_t start, vec3_t delta, double radius)
{
    double dx = delta.x;
    double dy = delta.y;
    double dz = delta.z;
    double squared = radius * radius;
    double c = start.x * start.x + start.y * start.y + start.z * start.z - squared;
    if (c <= 0)
        return 0;
    double a = dx * dx + dy * dy + dz * dz;
    double b = start.x * dx + start.y * dy + start.z * dz;
    if (a == 0 || b >= 0)
        return PHYSICS_SPHERE_MISS;
    /* The cross product avoids subtracting large nearly equal squares on long casts.
     * Use the conjugate quadratic root to avoid cancellation near the surface. */
    double u = start.y * dz - start.z * dy;
    double v = start.z * dx - start.x * dz;
    double w = start.x * dy - start.y * dx;
    double limit = a * squared;
    double disc = limit - (u * u + v * v + w * w);
    /* Recheck near cancellation or at the endpoint. The guard never inflates the sphere. */
    double guard = PHYSICS_DISCRIMINANT_ERROR * limit;
    if (disc < -guard)
        return PHYSICS_SPHERE_MISS;
    if (disc <= guard || -b >= a) {
        double t = -b >= a ? 1 : -b / a;
        double gap = physics_nearest_gap(start, delta, t, squared);
        if (gap <= 0)
            return gap == 0 ? t : PHYSICS_SPHERE_MISS;
        double slope = b + t * a;
        disc = slope * slope + a * gap;
    }
    return c / (-b + sqrt(disc));
}

static double physics_nearest_gap(physics_offset_t start, vec3_t delta, double t, double squared)
{
    double x = start.x + t * delta.x;
    double y = start.y + t * delta.y;
    double z = start.z + t * delta.z;
    return squared - (x * x + y * y + z * z);
}

static bool physics_touches(physics_sphere_t sphere, const physics_body_t *body, vec3_t center)
{
    double x = (double)sphere.center.x - center.x;
    double y = (double)sphere.center.y - center.y;
    double z = (double)sphere.center.z - center.z;
    double radius = sphere.radius_m;
    if (body->shape == PHYSICS_SHAPE_AABB) {
        x = fmax(0, fabs(x) - body->half_m.x);
        y = fmax(0, fabs(y) - body->half_m.y);
        z = fmax(0, fabs(z) - body->half_m.z);
    } else {
        radius += body->radius_m;
    }
    return x * x + y * y + z * z <= radius * radius;
}
