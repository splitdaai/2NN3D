/* physics_ray.c: read-only segment and sphere queries against occupied bodies. */

#include <math.h>

#include "nn3d/physics.h"

typedef struct {
    double enter, leave;
    vec3_t normal;
} physics_interval_t;

/* Rejects nonfinite query positions and directions. */
static bool physics_finite(vec3_t v);

/* Normalizes even a short direction or returns up when there is no direction. */
static vec3_t physics_unit(double x, double y, double z);

/* Clips an entry/exit interval to one box slab and records the latest entry face. */
static bool physics_clip(physics_interval_t *interval, double start, double delta, double half,
                         vec3_t axis);

/* Finds the first intersection in [0,1]. The caller initializes the interval. */
static bool physics_find_hit(physics_interval_t *interval, physics_ray_t ray,
                             const physics_body_t *body, vec3_t center);

/* Includes tangencies to a sphere or a box, including its edges and corners. */
static bool physics_touches(physics_sphere_t sphere, const physics_body_t *body, vec3_t center);

physics_status_t physics_cast_segment(float *out_fraction, const physics_world_t *world,
                                      physics_ray_t ray)
{
    if (out_fraction == NULL)
        return PHYSICS_ERR_ARG;
    physics_segment_hit_t hit;
    physics_status_t status = physics_cast_segment_hit(&hit, world, ray);
    if (status == PHYSICS_OK)
        *out_fraction = hit.fraction;
    return status;
}

physics_status_t physics_cast_segment_hit(physics_segment_hit_t *out, const physics_world_t *world,
                                          physics_ray_t ray)
{
    if (out == NULL || world == NULL || world->scene == NULL ||
        world->count > PHYSICS_MAX_BODIES || !physics_finite(ray.start) ||
        !physics_finite(ray.delta) || !isfinite(ray.clearance_m) || ray.clearance_m < 0)
        return PHYSICS_ERR_ARG;
    physics_segment_hit_t hit = {.body = NN_REF_NONE, .fraction = 1};
    double closest = 1;
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied || (ray.ignore_triggers && body->trigger))
            continue;
        size_t node = NN_NONE;
        if (scene_resolve_ref(world->scene, &node, body->node) != SCENE_OK)
            return PHYSICS_ERR_SCENE;
        if (node == ray.ignore_node)
            continue;
        vec3_t center;
        if (scene_world_position(world->scene, &center, node) != SCENE_OK)
            return PHYSICS_ERR_SCENE;
        physics_interval_t interval = {.leave = 1};
        if (!physics_find_hit(&interval, ray, body, center))
            continue;
        if (interval.enter >= closest && !nn_ref_is_none(hit.body))
            continue;
        closest = interval.enter;
        hit.body = (nn_ref_t){i, body->generation};
        hit.normal = interval.normal;
    }
    if (!nn_ref_is_none(hit.body)) {
        if (closest == 0)
            hit.normal = physics_unit(-ray.delta.x, -ray.delta.y, -ray.delta.z);
        hit.fraction = (float)closest;
        hit.point = vec_make((float)(ray.start.x + closest * ray.delta.x),
                             (float)(ray.start.y + closest * ray.delta.y),
                             (float)(ray.start.z + closest * ray.delta.z));
    }
    *out = hit;
    return PHYSICS_OK;
}

physics_status_t physics_overlap_sphere(nn_ref_t *out, size_t capacity, size_t *out_count,
                                        const physics_world_t *world, physics_sphere_t sphere)
{
    if ((out == NULL && capacity != 0) || out_count == NULL || world == NULL ||
        world->scene == NULL || world->count > PHYSICS_MAX_BODIES ||
        !physics_finite(sphere.center) || !isfinite(sphere.radius_m) || sphere.radius_m < 0)
        return PHYSICS_ERR_ARG;
    /* Stage indices so a stale node cannot leave a partially written result. */
    size_t slots[PHYSICS_MAX_BODIES];
    size_t count = 0;
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied)
            continue;
        size_t node = NN_NONE;
        if (scene_resolve_ref(world->scene, &node, body->node) != SCENE_OK)
            return PHYSICS_ERR_SCENE;
        if (node == sphere.ignore_node)
            continue;
        vec3_t center;
        if (scene_world_position(world->scene, &center, node) != SCENE_OK)
            return PHYSICS_ERR_SCENE;
        if (physics_touches(sphere, body, center))
            slots[count++] = i;
    }
    for (size_t i = 0; i < count && i < capacity; i++) {
        size_t slot = slots[i];
        out[i] = (nn_ref_t){slot, world->bodies[slot].generation};
    }
    *out_count = count;
    return count > capacity ? PHYSICS_ERR_FULL : PHYSICS_OK;
}

static bool physics_finite(vec3_t v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static vec3_t physics_unit(double x, double y, double z)
{
    double length = sqrt(x * x + y * y + z * z);
    if (length == 0)
        return vec_up();
    return vec_make((float)(x / length), (float)(y / length), (float)(z / length));
}

static bool physics_clip(physics_interval_t *interval, double start, double delta, double half,
                         vec3_t axis)
{
    if (delta == 0)
        return fabs(start) <= half;
    double a = (-half - start) / delta;
    double b = (half - start) / delta;
    double enter = fmin(a, b);
    if (enter > interval->enter) {
        interval->enter = enter;
        interval->normal = delta > 0 ? vec_scale(axis, -1) : axis;
    }
    interval->leave = fmin(interval->leave, fmax(a, b));
    return interval->enter <= interval->leave;
}

static bool physics_find_hit(physics_interval_t *interval, physics_ray_t ray,
                             const physics_body_t *body, vec3_t center)
{
    double x = (double)ray.start.x - center.x;
    double y = (double)ray.start.y - center.y;
    double z = (double)ray.start.z - center.z;
    double dx = ray.delta.x, dy = ray.delta.y, dz = ray.delta.z;
    double padding = ray.clearance_m;
    if (body->shape == PHYSICS_SHAPE_AABB) {
        return physics_clip(interval, x, dx, body->half_m.x + padding, vec_make(1, 0, 0)) &&
               physics_clip(interval, y, dy, body->half_m.y + padding, vec_up()) &&
               physics_clip(interval, z, dz, body->half_m.z + padding, vec_make(0, 0, 1));
    }
    double radius = body->radius_m + padding;
    double c = x * x + y * y + z * z - radius * radius;
    if (c <= 0)
        return true;
    double a = dx * dx + dy * dy + dz * dz;
    double b = x * dx + y * dy + z * dz;
    if (a == 0 || b >= 0)
        return false;
    /* The cross product avoids subtracting two large nearly equal squares on long casts.
     * Use the conjugate quadratic root to avoid cancellation near the surface. */
    double u = y * dz - z * dy, v = z * dx - x * dz, w = x * dy - y * dx;
    double disc = a * radius * radius - (u * u + v * v + w * w);
    if (disc < 0)
        return false;
    double t = c / (-b + sqrt(disc));
    if (t > 1)
        return false;
    interval->enter = t;
    interval->normal = radius == 0 ? physics_unit(-dx, -dy, -dz)
                                   : physics_unit(x + t * dx, y + t * dy, z + t * dz);
    return true;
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
