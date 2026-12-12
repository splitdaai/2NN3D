/* physics.c: owns root-body integration, terrain contact, and pair response. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stddef.h>
#ifndef NN3D_BLOCK_BROADPHASE
#define NN3D_BLOCK_BROADPHASE 0
#endif

#if defined(_MSC_VER) && NN3D_BLOCK_BROADPHASE
#include <intrin.h>
#endif

#include "generation.h"
#include "nn3d/id.h"
#include "nn3d/physics.h"

enum { PHYSICS_SOLVE_ITERS = 4 };

static const float PHYSICS_GRAVITY_MPS2 = -9.81f;
static const float PHYSICS_SLOP_M = 0.01f;
static const float PHYSICS_GAP_MIN = 0.0001f;
static const float PHYSICS_NORMAL_Y_MIN = 0.2f;
static const float PHYSICS_GROUND_Y = 0.5f;
static const float PHYSICS_ACCEL_MIN = 0.05f;
static const float PHYSICS_DAMP = 4.0f;
static const float PHYSICS_FRICTION_MEAN = 0.5f;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define PHYSICS_TRY(expr)                         \
    do {                                          \
        physics_status_t physics_try_s_ = (expr); \
        if (physics_try_s_ != PHYSICS_OK)         \
            return physics_try_s_;                \
    } while (0)

typedef struct {
    vec3_t normal;
    float penetration_m;
} physics_hit_t;

/* Finds the first vacancy or the append position. */
static size_t physics_find_free_slot(const physics_world_t *world);

/* Installs a new allocation in caller-owned slot storage. A zero generation is reserved. */
static void physics_fill_body(physics_body_t *body, nn_ref_t node, uint64_t generation,
                              physics_desc_t desc);

/* Excludes trailing vacancies from the iteration range. */
static void physics_trim_slots(physics_world_t *world);

/* Contact detection only reads body properties and a snapshot of its centre. */
typedef struct {
    const physics_body_t *body;
    vec3_t position;
} physics_shape_pose_t;

/* A collision participant borrows a body and its mutable position for one solver pass. */
typedef struct {
    physics_body_t *body;
    vec3_t *position;
} physics_participant_t;

/* Rejects a NULL world or a body index past the end. */
static physics_status_t physics_validate_body(const physics_world_t *world, size_t body);

/* Rejects a step that cannot run. */
static physics_status_t physics_validate_step(const physics_world_t *world, float dt_s);

/* Copies root positions out of the scene. Fails when a body is not a root. */
static physics_status_t physics_pull(const physics_world_t *world, vec3_t *positions);

/* Writes positions back onto root nodes. */
static physics_status_t physics_push(physics_world_t *world, const vec3_t *positions);

/* Integrates every body. */
static void physics_integrate_all(physics_world_t *world, vec3_t *positions, float dt_s);

/* Integrates one body. Clears its acceleration. */
static void physics_integrate_body(physics_body_t *body, vec3_t *position, vec3_t gravity,
                                   float dt_s);

/* Limits horizontal speed when the body asks for a cap. */
static void physics_clamp_horizontal(physics_body_t *body);

/* Damps horizontal speed while coasting on the ground. */
static void physics_damp_ground(physics_body_t *body, float dt_s);

/* Resolves dynamic bodies against the heightfield. NULL terrain skips this. */
static void physics_terrain_all(physics_world_t *world, vec3_t *positions,
                                const terrain_t *terrain);

/* Corrects height at the body's centre and removes velocity into the slope. */
static void physics_resolve_terrain(physics_body_t *body, vec3_t *position,
                                    const terrain_t *terrain);

/* Lowest point of the shape. */
static float physics_bottom(vec3_t position, const physics_body_t *body);

/* Solves pair contacts and repairs any resulting terrain penetration. */
static void physics_solve_all(physics_world_t *world, vec3_t *positions,
                              const terrain_t *terrain);

/* One sequential pass over unique pairs. */
static void physics_solve_pass(physics_world_t *world, vec3_t *positions,
                               const terrain_t *terrain);

/* Solves each occupied pair whose first slot is first. */
static void physics_solve_neighbors(physics_world_t *world, vec3_t *positions, size_t first,
                                    const terrain_t *terrain);

/* Separates one overlapping pair and applies an impulse. True for any contact. */
static bool physics_solve_pair(physics_participant_t a, physics_participant_t b,
                               const terrain_t *terrain);

#if NN3D_BLOCK_BROADPHASE
enum {
    PHYSICS_LANES = 32,
    PHYSICS_BINS = 32,
    PHYSICS_WIDE = PHYSICS_BINS,
    PHYSICS_BLOCK_THRESHOLD = 16,
    PHYSICS_WORDS = (PHYSICS_MAX_BODIES + PHYSICS_LANES - 1) / PHYSICS_LANES
};

typedef enum { PHYSICS_XZ, PHYSICS_XY, PHYSICS_YZ } physics_plane_t;

/* A lane is one body slot. Each projected axis has a ring of two-metre bins.
 * Wrapping, oversized shapes and old positions can add candidates but never
 * remove one. The regular shape tests still decide every contact. */
typedef struct {
    uint32_t u[PHYSICS_BINS + 1];
    uint32_t v[PHYSICS_BINS + 1];
} physics_bins_t;

typedef struct {
    uint32_t lo, hi;
} physics_span_t;

typedef struct {
    physics_span_t u, v;
} physics_bounds_t;

/* Pick the two widest axes of live centres once per step, favouring XZ on ties. */
static physics_plane_t physics_plane(const physics_world_t *world, const vec3_t *positions);

/* Quantize an interval. Wide intervals use a catch-all bin. */
static physics_span_t physics_span(float center, float radius);

/* Gets conservative bin ranges for a sphere or box. */
static physics_bounds_t physics_bounds(physics_participant_t part, physics_plane_t plane);

/* Register an initial or corrected position without losing any prior candidates. */
static void physics_include(physics_bins_t *bins, size_t slot, physics_bounds_t bounds);

/* Return a superset of the slots touching the query along one axis. */
static uint32_t physics_axis_mask(const uint32_t *bins, physics_span_t span);

/* Find the lowest set bit in a nonempty word to keep solver order identical. */
static size_t physics_lowest_slot(uint32_t mask);

/* Drop whole groups of 32 slots using intersected axis masks. */
static bool physics_block_neighbors(physics_world_t *world, vec3_t *positions, size_t first,
                                    const terrain_t *terrain, physics_bins_t *groups,
                                    physics_plane_t plane);

/* Rebuild the masks once per tick and repair them during contact resolution. */
static void physics_solve_blocks(physics_world_t *world, vec3_t *positions,
                                 const terrain_t *terrain);
#endif

/* Rechecks the floor only when separation could have pushed the body into it. */
static void physics_recheck_terrain(physics_participant_t part, vec3_t before,
                                    const terrain_t *terrain);

/* True when the shapes overlap. Normal points from A toward B. */
static bool physics_contact(physics_hit_t *out, physics_shape_pose_t a,
                            physics_shape_pose_t b);

/* Sphere versus sphere. */
static bool physics_sphere_sphere(physics_hit_t *out, physics_shape_pose_t a,
                                  physics_shape_pose_t b);

/* AABB versus AABB. */
static bool physics_aabb_aabb(physics_hit_t *out, physics_shape_pose_t a,
                              physics_shape_pose_t b);

/* Sphere A versus AABB B. */
static bool physics_sphere_aabb(physics_hit_t *out, physics_shape_pose_t sphere,
                                physics_shape_pose_t box);

/* Sphere center inside the box. */
static bool physics_sphere_inside(vec3_t local, vec3_t half, float radius_m, physics_hit_t *out);

/* Moves the pair apart along normal. */
static void physics_separate(physics_participant_t a, physics_participant_t b, physics_hit_t hit);

/* Applies a normal impulse. Restitution is already combined. */
static void physics_apply_impulse(physics_body_t *a, physics_body_t *b,
                                  vec3_t normal, float restitution);

/* Removes a fraction of the tangential relative velocity. */
static void physics_apply_friction(physics_body_t *a, physics_body_t *b, vec3_t normal);

/* Marks the upper body as grounded when the normal is mostly vertical. */
static void physics_mark_ground(physics_body_t *a, physics_body_t *b, vec3_t normal);

physics_status_t physics_init(physics_world_t *world, scene_t *scene)
{
    if (world == NULL || scene == NULL)
        return PHYSICS_ERR_ARG;
    world->scene = scene;
    world->count = 0;
    world->gravity_mps2 = vec_make(0.0f, PHYSICS_GRAVITY_MPS2, 0.0f);
    return PHYSICS_OK;
}

physics_status_t physics_add(physics_world_t *world, size_t *out_body, physics_desc_t desc)
{
    if (world == NULL || out_body == NULL)
        return PHYSICS_ERR_ARG;
    if (nn_is_none(desc.node) || desc.inverse_mass < 0.0f)
        return PHYSICS_ERR_ARG;
    size_t slot = physics_find_free_slot(world);
    if (slot == PHYSICS_MAX_BODIES)
        return PHYSICS_ERR_FULL;
    nn_ref_t node = {0};
    if (scene_capture_ref(world->scene, &node, desc.node) != SCENE_OK)
        return PHYSICS_ERR_SCENE;
    uint64_t generation = nn_issue_generation();
    if (generation == 0)
        return PHYSICS_ERR_GENERATIONS;
    physics_fill_body(&world->bodies[slot], node, generation, desc);
    *out_body = slot;
    if (slot == world->count)
        world->count++;
    return PHYSICS_OK;
}

physics_status_t physics_capture_ref(const physics_world_t *world, nn_ref_t *out, size_t body)
{
    if (out == NULL)
        return PHYSICS_ERR_ARG;
    PHYSICS_TRY(physics_validate_body(world, body));
    *out = (nn_ref_t){ .slot = body, .generation = world->bodies[body].generation };
    return PHYSICS_OK;
}

physics_status_t physics_resolve_ref(const physics_world_t *world, size_t *out, nn_ref_t ref)
{
    if (out == NULL)
        return PHYSICS_ERR_ARG;
    if (world == NULL || world->scene == NULL)
        return PHYSICS_ERR_ARG;
    if (ref.slot >= PHYSICS_MAX_BODIES || ref.generation == 0)
        return PHYSICS_ERR_BOUNDS;
    if (ref.slot >= world->count || !world->bodies[ref.slot].occupied ||
        world->bodies[ref.slot].generation != ref.generation)
        return PHYSICS_ERR_STALE;
    *out = ref.slot;
    return PHYSICS_OK;
}

physics_status_t physics_remove(physics_world_t *world, size_t body)
{
    PHYSICS_TRY(physics_validate_body(world, body));
    assert(world->bodies[body].occupied);
    world->bodies[body].occupied = false;
    physics_trim_slots(world);
    return PHYSICS_OK;
}

physics_status_t physics_set_accel(physics_world_t *world, size_t body, vec3_t accel_mps2)
{
    PHYSICS_TRY(physics_validate_body(world, body));
    world->bodies[body].accel_mps2 = accel_mps2;
    return PHYSICS_OK;
}

physics_status_t physics_set_velocity(physics_world_t *world, size_t body, vec3_t velocity_mps)
{
    PHYSICS_TRY(physics_validate_body(world, body));
    world->bodies[body].velocity_mps = velocity_mps;
    return PHYSICS_OK;
}

physics_status_t physics_velocity(const physics_world_t *world, vec3_t *out_velocity, size_t body)
{
    PHYSICS_TRY(physics_validate_body(world, body));
    if (out_velocity == NULL)
        return PHYSICS_ERR_ARG;
    *out_velocity = world->bodies[body].velocity_mps;
    return PHYSICS_OK;
}

physics_status_t physics_grounded(const physics_world_t *world, bool *out_grounded, size_t body)
{
    PHYSICS_TRY(physics_validate_body(world, body));
    if (out_grounded == NULL)
        return PHYSICS_ERR_ARG;
    *out_grounded = world->bodies[body].on_ground;
    return PHYSICS_OK;
}

physics_status_t physics_step(physics_world_t *world, const terrain_t *terrain, float dt_s)
{
    PHYSICS_TRY(physics_validate_step(world, dt_s));
    vec3_t positions[PHYSICS_MAX_BODIES];
    PHYSICS_TRY(physics_pull(world, positions));
    physics_integrate_all(world, positions, dt_s);
    physics_terrain_all(world, positions, terrain);
    physics_solve_all(world, positions, terrain);
    return physics_push(world, positions);
}

static size_t physics_find_free_slot(const physics_world_t *world)
{
    assert(world != NULL && world->count <= PHYSICS_MAX_BODIES);
    size_t slot = 0;
    while (slot < world->count && world->bodies[slot].occupied)
        slot++;
    return slot;
}

static void physics_fill_body(physics_body_t *body, nn_ref_t node, uint64_t generation,
                              physics_desc_t desc)
{
    assert(body != NULL && generation != 0 && node.generation != 0);
    *body = (physics_body_t){
        .occupied = true,
        .generation = generation,
        .node = node,
        .shape = desc.shape,
        .radius_m = desc.radius_m,
        .half_m = desc.half_m,
        .inverse_mass = desc.inverse_mass,
        .restitution = desc.restitution,
        .friction = desc.friction,
        .max_horizontal_mps = desc.max_horizontal_mps
    };
}

static physics_status_t physics_validate_body(const physics_world_t *world, size_t body)
{
    if (world == NULL || world->scene == NULL)
        return PHYSICS_ERR_ARG;
    if (body >= world->count || !world->bodies[body].occupied)
        return PHYSICS_ERR_BOUNDS;
    return PHYSICS_OK;
}

static void physics_trim_slots(physics_world_t *world)
{
    assert(world != NULL && world->count <= PHYSICS_MAX_BODIES);
    while (world->count > 0 && !world->bodies[world->count - 1].occupied)
        world->count--;
}

static physics_status_t physics_validate_step(const physics_world_t *world, float dt_s)
{
    if (world == NULL || world->scene == NULL)
        return PHYSICS_ERR_ARG;
    if (dt_s <= 0.0f)
        return PHYSICS_ERR_ARG;
    return PHYSICS_OK;
}

static physics_status_t physics_pull(const physics_world_t *world, vec3_t *positions)
{
    assert(positions != NULL);
    for (size_t idx = 0; idx < world->count; idx++) {
        const scene_t *scene = world->scene;
        const physics_body_t *body = &world->bodies[idx];

        if (!body->occupied)
            continue;
        size_t slot = NN_NONE;
        if (scene_resolve_ref(scene, &slot, body->node) != SCENE_OK)
            return PHYSICS_ERR_SCENE;
        const scene_node_t *node = &scene->nodes[slot];
        if (!nn_is_none(node->parent))
            return PHYSICS_ERR_SCENE;
        positions[idx] = node->position;
    }
    return PHYSICS_OK;
}

static void physics_integrate_all(physics_world_t *world, vec3_t *positions, float dt_s)
{
    for (size_t idx = 0; idx < world->count; idx++) {
        if (world->bodies[idx].occupied)
            physics_integrate_body(&world->bodies[idx], &positions[idx], world->gravity_mps2, dt_s);
    }
}

static void physics_terrain_all(physics_world_t *world, vec3_t *positions,
                                const terrain_t *terrain)
{
    if (terrain == NULL)
        return;
    for (size_t idx = 0; idx < world->count; idx++) {
        if (world->bodies[idx].occupied && world->bodies[idx].inverse_mass > 0)
            physics_resolve_terrain(&world->bodies[idx], &positions[idx], terrain);
    }
}

static void physics_solve_all(physics_world_t *world, vec3_t *positions,
                              const terrain_t *terrain)
{
#if NN3D_BLOCK_BROADPHASE
    if (world->count >= PHYSICS_BLOCK_THRESHOLD) {
        physics_solve_blocks(world, positions, terrain);
        return;
    }
#endif
    for (size_t iter = 0; iter < (size_t)PHYSICS_SOLVE_ITERS; iter++)
        physics_solve_pass(world, positions, terrain);
}

static physics_status_t physics_push(physics_world_t *world, const vec3_t *positions)
{
    for (size_t idx = 0; idx < world->count; idx++) {
        if (!world->bodies[idx].occupied)
            continue;
        /* Sloped terrain and pair impulses can add horizontal speed after integration. */
        physics_clamp_horizontal(&world->bodies[idx]);
        /* physics_pull resolved every live reference. No step phase changes membership. */
        scene_status_t status = scene_set_position(world->scene, world->bodies[idx].node.slot,
                                                   positions[idx]);

        if (status != SCENE_OK)
            return PHYSICS_ERR_SCENE;
    }
    return PHYSICS_OK;
}

static void physics_integrate_body(physics_body_t *body, vec3_t *position, vec3_t gravity,
                                   float dt_s)
{
    assert(body != NULL);
    assert(position != NULL);
    assert(dt_s > 0.0f);
    if (body->inverse_mass <= 0.0f) {
        body->velocity_mps = vec_zero();
        body->accel_mps2 = vec_zero();
        assert(body->inverse_mass == 0.0f);
        return;
    }
    bool grounded = body->on_ground;
    physics_damp_ground(body, dt_s);
    vec3_t accel = vec_add(body->accel_mps2, gravity);
    if (grounded && accel.y < 0.0f)
        accel.y = 0.0f;
    body->on_ground = false;
    body->velocity_mps = vec_add(body->velocity_mps, vec_scale(accel, dt_s));
    physics_clamp_horizontal(body);
    *position = vec_add(*position, vec_scale(body->velocity_mps, dt_s));
    body->accel_mps2 = vec_zero();
}

static void physics_resolve_terrain(physics_body_t *body, vec3_t *position,
                                    const terrain_t *terrain)
{
    float ground = 0.0f;

    if (terrain_surface_height(terrain, &ground, position->x, position->z) != TERRAIN_OK)
        return;
    float sink = ground - physics_bottom(*position, body);
    if (sink <= 0.0f) {
        if (sink >= -PHYSICS_SLOP_M && body->velocity_mps.y <= 0.0f)
            body->on_ground = true;
        return;
    }
    /* Moving along a smoothed normal can shift the centre onto a higher triangle. */
    position->y += sink;
    body->on_ground = true;
    vec3_t normal = vec_up();
    if (terrain_normal(terrain, &normal, position->x, position->z) != TERRAIN_OK ||
        normal.y < PHYSICS_NORMAL_Y_MIN) {
        if (body->velocity_mps.y < 0.0f)
            body->velocity_mps.y = 0.0f;
        return;
    }
    float into = vec_dot(body->velocity_mps, normal);
    if (into < 0.0f)
        body->velocity_mps = vec_sub(body->velocity_mps, vec_scale(normal, into));
    assert(physics_bottom(*position, body) + PHYSICS_SLOP_M >= ground - PHYSICS_SLOP_M);
}

static void physics_solve_pass(physics_world_t *world, vec3_t *positions,
                               const terrain_t *terrain)
{
    assert(world != NULL && positions != NULL);
    for (size_t first = 0; first < world->count; first++) {
        if (world->bodies[first].occupied)
            physics_solve_neighbors(world, positions, first, terrain);
    }
}

static void physics_solve_neighbors(physics_world_t *world, vec3_t *positions, size_t first,
                                    const terrain_t *terrain)
{
    assert(world != NULL && positions != NULL && first < world->count);
    physics_participant_t a = { .body = &world->bodies[first], .position = &positions[first] };
    for (size_t next = first + 1; next < world->count; next++) {
        if (!world->bodies[next].occupied)
            continue;
        physics_participant_t b = { .body = &world->bodies[next], .position = &positions[next] };
        physics_solve_pair(a, b, terrain);
    }
}

#if NN3D_BLOCK_BROADPHASE
static physics_plane_t physics_plane(const physics_world_t *world, const vec3_t *positions)
{
    vec3_t lo = {FLT_MAX, FLT_MAX, FLT_MAX};
    vec3_t hi = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (size_t i = 0; i < world->count; i++) {
        if (!world->bodies[i].occupied)
            continue;
        vec3_t p = positions[i];
        lo.x = p.x < lo.x ? p.x : lo.x;
        lo.y = p.y < lo.y ? p.y : lo.y;
        lo.z = p.z < lo.z ? p.z : lo.z;
        hi.x = p.x > hi.x ? p.x : hi.x;
        hi.y = p.y > hi.y ? p.y : hi.y;
        hi.z = p.z > hi.z ? p.z : hi.z;
    }
    vec3_t span = vec_sub(hi, lo);
    if (span.y <= span.x && span.y <= span.z)
        return PHYSICS_XZ;
    return span.x < span.z ? PHYSICS_YZ : PHYSICS_XY;
}

static physics_span_t physics_span(float center, float radius)
{
    const float pad = 8.0f * FLT_EPSILON;
    const float half = 0.5f;
    const float limit = 8388608.0f;
    const physics_span_t wide = {PHYSICS_WIDE, PHYSICS_WIDE};
    if (!(radius >= 0))
        return wide;

    /* Account for rounding in the distance and closest-point tests. Check
     * bounds before integer conversion, including non-finite input. */
    float extent = radius + pad * (1 + fabsf(center) + radius);
    float lo = floorf((center - extent) * half + half);
    float hi = floorf((center + extent) * half + half);
    if (!(lo >= -limit && hi <= limit && hi - lo <= 1))
        return wide;
    return (physics_span_t){ (uint32_t)(int32_t)lo % PHYSICS_BINS,
                             (uint32_t)(int32_t)hi % PHYSICS_BINS };
}

static physics_bounds_t physics_bounds(physics_participant_t part, physics_plane_t plane)
{
    vec3_t p = *part.position;
    const physics_body_t *body = part.body;
    float r = body->radius_m;
    vec3_t half = body->shape == PHYSICS_SHAPE_AABB ? body->half_m : (vec3_t){r, r, r};
    return (physics_bounds_t){
        .u = plane == PHYSICS_YZ ? physics_span(p.y, half.y) : physics_span(p.x, half.x),
        .v = plane == PHYSICS_XY ? physics_span(p.y, half.y) : physics_span(p.z, half.z)
    };
}

static void physics_include(physics_bins_t *bins, size_t slot, physics_bounds_t bounds)
{
    uint32_t bit = UINT32_C(1) << (slot % PHYSICS_LANES);
    bins->u[bounds.u.lo] |= bit;
    bins->u[bounds.u.hi] |= bit;
    bins->v[bounds.v.lo] |= bit;
    bins->v[bounds.v.hi] |= bit;
}

static uint32_t physics_axis_mask(const uint32_t *bins, physics_span_t span)
{
    if (span.lo == PHYSICS_WIDE)
        return UINT32_MAX;
    return bins[span.lo] | bins[span.hi] | bins[PHYSICS_WIDE];
}

static size_t physics_lowest_slot(uint32_t mask)
{
    assert(mask != 0);
#if defined(__GNUC__) || defined(__clang__)
    return (size_t)__builtin_ctz(mask);
#elif defined(_MSC_VER)
    unsigned long index = 0;
    _BitScanForward(&index, mask);
    return (size_t)index;
#else
    size_t index = 0;
    while ((mask & 1) == 0) {
        mask >>= 1;
        index++;
    }
    return index;
#endif
}

static bool physics_block_neighbors(physics_world_t *world, vec3_t *positions, size_t first,
                                    const terrain_t *terrain, physics_bins_t *groups,
                                    physics_plane_t plane)
{
    physics_participant_t a = { .body = &world->bodies[first], .position = &positions[first] };
    physics_bounds_t query = physics_bounds(a, plane);
    bool touched = false;
    size_t next = first + 1;
    while (next < world->count) {
        size_t word = next / PHYSICS_LANES;
        const physics_bins_t *bins = &groups[word];
        uint32_t mask = physics_axis_mask(bins->u, query.u) & physics_axis_mask(bins->v, query.v);
        mask &= UINT32_MAX << (next % PHYSICS_LANES);
        if (mask == 0) {
            next = (word + 1) * PHYSICS_LANES;
            continue;
        }
        /* A wide query on both axes can include holes and unused tail bits. */
        size_t other = word * PHYSICS_LANES + physics_lowest_slot(mask);
        if (other >= world->count)
            break;
        next = other + 1;
        if (!world->bodies[other].occupied)
            continue;
        physics_participant_t b = { .body = &world->bodies[other], .position = &positions[other] };
        if (!physics_solve_pair(a, b, terrain))
            continue;
        touched = true;
        /* Refresh the query before looking at the rest of this very word. */
        query = physics_bounds(a, plane);
        physics_include(&groups[first / PHYSICS_LANES], first, query);
        physics_include(&groups[word], other, physics_bounds(b, plane));
    }
    return touched;
}

static void physics_solve_blocks(physics_world_t *world, vec3_t *positions,
                                 const terrain_t *terrain)
{
    physics_bins_t groups[PHYSICS_WORDS];
    physics_plane_t plane = physics_plane(world, positions);
    for (size_t i = 0; i < world->count; i++) {
        physics_bins_t *group = &groups[i / PHYSICS_LANES];
        if (i % PHYSICS_LANES == 0)
            *group = (physics_bins_t){0};
        if (world->bodies[i].occupied) {
            physics_participant_t part = { .body = &world->bodies[i], .position = &positions[i] };
            physics_include(group, i, physics_bounds(part, plane));
        }
    }
    for (size_t iter = 0; iter < PHYSICS_SOLVE_ITERS; iter++) {
        bool touched = false;
        for (size_t i = 0; i < world->count; i++) {
            if (world->bodies[i].occupied)
                touched |= physics_block_neighbors(world, positions, i, terrain, groups, plane);
        }
        /* With no contacts there was no change and repeating cannot add a hit. */
        if (!touched)
            break;
    }
}
#endif

static void physics_damp_ground(physics_body_t *body, float dt_s)
{
    assert(body != NULL);
    if (!body->on_ground)
        return;
    if (vec_length(body->accel_mps2) >= PHYSICS_ACCEL_MIN)
        return;
    float keep = 1.0f / (1.0f + PHYSICS_DAMP * dt_s);
    body->velocity_mps.x *= keep;
    body->velocity_mps.z *= keep;
}

static void physics_clamp_horizontal(physics_body_t *body)
{
    if (body->max_horizontal_mps <= 0.0f)
        return;
    vec3_t horizontal = body->velocity_mps;
    horizontal.y = 0.0f;
    float speed = vec_length(horizontal);
    if (speed <= body->max_horizontal_mps)
        return;
    horizontal = vec_scale(horizontal, body->max_horizontal_mps / speed);
    body->velocity_mps.x = horizontal.x;
    body->velocity_mps.z = horizontal.z;
    assert(vec_length(horizontal) <= body->max_horizontal_mps + PHYSICS_SLOP_M);
}

static float physics_bottom(vec3_t position, const physics_body_t *body)
{
    if (body->shape == PHYSICS_SHAPE_AABB)
        return position.y - body->half_m.y;
    return position.y - body->radius_m;
}

static bool physics_solve_pair(physics_participant_t a, physics_participant_t b,
                               const terrain_t *terrain)
{
    assert(a.body != NULL && b.body != NULL);
    assert(a.position != NULL && b.position != NULL);
    physics_hit_t hit = {0};

    physics_shape_pose_t first = { .body = a.body, .position = *a.position };
    physics_shape_pose_t second = { .body = b.body, .position = *b.position };
    if (!physics_contact(&hit, first, second))
        return false;
    physics_separate(a, b, hit);
    float restitution = a.body->restitution < b.body->restitution
                      ? a.body->restitution : b.body->restitution;
    physics_apply_impulse(a.body, b.body, hit.normal, restitution);
    physics_apply_friction(a.body, b.body, hit.normal);
    physics_mark_ground(a.body, b.body, hit.normal);
    if (terrain != NULL && hit.penetration_m > PHYSICS_SLOP_M) {
        physics_recheck_terrain(a, first.position, terrain);
        physics_recheck_terrain(b, second.position, terrain);
    }
    return true;
}

static void physics_recheck_terrain(physics_participant_t part, vec3_t before,
                                    const terrain_t *terrain)
{
    if (part.body->inverse_mass == 0)
        return;
    vec3_t after = *part.position;
    if (after.x != before.x || after.z != before.z || after.y < before.y)
        physics_resolve_terrain(part.body, part.position, terrain);
}

static bool physics_contact(physics_hit_t *out, physics_shape_pose_t a,
                            physics_shape_pose_t b)
{
    if (a.body->shape == PHYSICS_SHAPE_SPHERE && b.body->shape == PHYSICS_SHAPE_SPHERE)
        return physics_sphere_sphere(out, a, b);
    if (a.body->shape == PHYSICS_SHAPE_AABB && b.body->shape == PHYSICS_SHAPE_AABB)
        return physics_aabb_aabb(out, a, b);
    if (a.body->shape == PHYSICS_SHAPE_SPHERE && b.body->shape == PHYSICS_SHAPE_AABB)
        return physics_sphere_aabb(out, a, b);
    if (a.body->shape == PHYSICS_SHAPE_AABB && b.body->shape == PHYSICS_SHAPE_SPHERE) {
        bool hit = physics_sphere_aabb(out, b, a);

        if (hit)
            out->normal = vec_scale(out->normal, -1.0f);
        return hit;
    }
    return false;
}

static void physics_separate(physics_participant_t a, physics_participant_t b, physics_hit_t hit)
{
    assert(a.body != NULL && b.body != NULL);
    assert(a.position != NULL && b.position != NULL);
    float inv = a.body->inverse_mass + b.body->inverse_mass;
    float corrected = hit.penetration_m - PHYSICS_SLOP_M;

    if (inv <= 0.0f || corrected <= 0.0f)
        return;
    float move_a = corrected * (a.body->inverse_mass / inv);
    float move_b = corrected * (b.body->inverse_mass / inv);
    *a.position = vec_sub(*a.position, vec_scale(hit.normal, move_a));
    *b.position = vec_add(*b.position, vec_scale(hit.normal, move_b));
}

static void physics_apply_impulse(physics_body_t *a, physics_body_t *b,
                                  vec3_t normal, float restitution)
{
    float inv = a->inverse_mass + b->inverse_mass;
    vec3_t relative = vec_sub(b->velocity_mps, a->velocity_mps);
    float into = vec_dot(relative, normal);

    if (inv <= 0.0f || into >= 0.0f)
        return;
    float impulse = -(1.0f + restitution) * into / inv;
    a->velocity_mps = vec_sub(a->velocity_mps, vec_scale(normal, impulse * a->inverse_mass));
    b->velocity_mps = vec_add(b->velocity_mps, vec_scale(normal, impulse * b->inverse_mass));
}

static void physics_apply_friction(physics_body_t *a, physics_body_t *b, vec3_t normal)
{
    float inv = a->inverse_mass + b->inverse_mass;
    vec3_t relative = vec_sub(b->velocity_mps, a->velocity_mps);
    vec3_t tangent = vec_sub(relative, vec_scale(normal, vec_dot(relative, normal)));
    float keep = 1.0f - PHYSICS_FRICTION_MEAN * (a->friction + b->friction);

    if (inv <= 0.0f)
        return;
    if (keep < 0.0f)
        keep = 0.0f;
    vec3_t removed = vec_scale(tangent, 1.0f - keep);
    a->velocity_mps = vec_add(a->velocity_mps, vec_scale(removed, a->inverse_mass / inv));
    b->velocity_mps = vec_sub(b->velocity_mps, vec_scale(removed, b->inverse_mass / inv));
}

static void physics_mark_ground(physics_body_t *a, physics_body_t *b, vec3_t normal)
{
    if (normal.y >= PHYSICS_GROUND_Y)
        b->on_ground = true;
    if (normal.y <= -PHYSICS_GROUND_Y)
        a->on_ground = true;
}

static bool physics_sphere_sphere(physics_hit_t *out, physics_shape_pose_t a,
                                  physics_shape_pose_t b)
{
    assert(a.body != NULL && b.body != NULL);
    vec3_t delta = vec_sub(b.position, a.position);
    float dist = vec_length(delta);
    float need = a.body->radius_m + b.body->radius_m;

    if (dist >= need)
        return false;
    if (dist <= PHYSICS_GAP_MIN) {
        out->normal = vec_up();
        out->penetration_m = need;
        return true;
    }
    out->normal = vec_scale(delta, 1.0f / dist);
    out->penetration_m = need - dist;
    return true;
}

static bool physics_aabb_aabb(physics_hit_t *out, physics_shape_pose_t a,
                              physics_shape_pose_t b)
{
    assert(a.body != NULL && b.body != NULL);
    float dx = b.position.x - a.position.x;
    float x = a.body->half_m.x + b.body->half_m.x - fabsf(dx);
    if (x <= 0)
        return false;
    float dy = b.position.y - a.position.y;
    float y = a.body->half_m.y + b.body->half_m.y - fabsf(dy);
    if (y <= 0)
        return false;
    float dz = b.position.z - a.position.z;
    float z = a.body->half_m.z + b.body->half_m.z - fabsf(dz);
    if (z <= 0)
        return false;

    /* Preserve X, Y, Z tie order and the sign of all components of a negative normal. */
    if (x <= y && x <= z) {
        out->penetration_m = x;
        out->normal = vec_scale(vec_make(1, 0, 0), dx >= 0 ? 1.0f : -1.0f);
    } else if (y <= z) {
        out->penetration_m = y;
        out->normal = vec_scale(vec_up(), dy >= 0 ? 1.0f : -1.0f);
    } else {
        out->penetration_m = z;
        out->normal = vec_scale(vec_make(0, 0, 1), dz >= 0 ? 1.0f : -1.0f);
    }
    return true;
}

static bool physics_sphere_aabb(physics_hit_t *out, physics_shape_pose_t sphere,
                                physics_shape_pose_t box)
{
    assert(sphere.body != NULL && box.body != NULL);
    vec3_t local = vec_sub(sphere.position, box.position);
    vec3_t clamped = vec_clamp(local, vec_scale(box.body->half_m, -1.0f), box.body->half_m);
    vec3_t closest = vec_add(box.position, clamped);
    vec3_t delta = vec_sub(sphere.position, closest);
    float dist = vec_length(delta);

    if (dist > sphere.body->radius_m)
        return false;
    if (dist <= PHYSICS_GAP_MIN)
        return physics_sphere_inside(local, box.body->half_m, sphere.body->radius_m, out);
    out->normal = vec_scale(delta, -1.0f / dist);
    out->penetration_m = sphere.body->radius_m - dist;
    return true;
}

static bool physics_sphere_inside(vec3_t local, vec3_t half, float radius_m, physics_hit_t *out)
{
    float px = half.x - fabsf(local.x);
    vec3_t exit = vec_make(1.0f, 0.0f, 0.0f);
    float depth = px;

    if (local.x < 0.0f)
        exit = vec_make(-1.0f, 0.0f, 0.0f);
    float py = half.y - fabsf(local.y);
    if (py < depth) {
        depth = py;
        exit = local.y >= 0.0f ? vec_up() : vec_scale(vec_up(), -1.0f);
    }
    float pz = half.z - fabsf(local.z);
    if (pz < depth) {
        depth = pz;
        exit = local.z >= 0.0f ? vec_make(0.0f, 0.0f, 1.0f) : vec_make(0.0f, 0.0f, -1.0f);
    }
    out->normal = vec_scale(exit, -1.0f);
    out->penetration_m = depth + radius_m;
    return true;
}
