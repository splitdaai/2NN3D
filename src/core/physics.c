/* physics.c: owns root-body integration, terrain contact, and pair response. */

#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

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

typedef struct {
    float overlap;
    vec3_t normal;
} physics_axis_t;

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

/* Sets one pair bit and reports a transition. A row's own slot represents terrain. */
static bool physics_pair_changed(physics_body_t *body, size_t other, bool active);

/* Transfer continuing overlaps before any newly solid row is reused for contacts. */
static void physics_sync_triggers(physics_world_t *world);

/* Appends one event using current generations. A full report never stops the solver. */
static void physics_report(physics_world_t *world, size_t a, size_t b, physics_event_kind_t kind,
                           vec3_t normal, float approach_mps);

/* Samples trigger overlaps at the solved poses, once per pair including trigger pairs. */
static void physics_triggers(physics_world_t *world, const vec3_t *positions,
                             const terrain_t *terrain);

/* Emits only transitions between consecutive overlap samples. */
static void physics_trigger_pair(physics_world_t *world, size_t a, size_t b, bool overlap);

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

/* Resolves every body against the heightfield. NULL terrain skips this. */
static void physics_terrain_all(physics_world_t *world, vec3_t *positions,
                                const terrain_t *terrain);

/* Pushes one body out of the heightfield along the surface normal. */
static void physics_resolve_terrain(physics_world_t *world, size_t index, vec3_t *position,
                                    const terrain_t *terrain);

/* Lowest point of the shape. */
static float physics_bottom(vec3_t position, const physics_body_t *body);

/* Solves pair contacts for a fixed iteration count. */
static void physics_solve_all(physics_world_t *world, vec3_t *positions);

/* One Jacobi pass over unique pairs. */
static void physics_solve_pass(physics_world_t *world, vec3_t *positions);

/* Solves each occupied pair whose first slot is first. */
static void physics_solve_neighbors(physics_world_t *world, vec3_t *positions, size_t first);

/* Separates one overlapping pair and applies an impulse. */
static void physics_solve_pair(physics_world_t *world, physics_participant_t a,
                               physics_participant_t b);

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

/* One separating axis. Positive normal follows the sign of delta. */
static physics_axis_t physics_overlap_axis(float delta, float reach, vec3_t positive);

/* Picks the shallowest overlapping axis. */
static physics_hit_t physics_shallowest(physics_axis_t x, physics_axis_t y, physics_axis_t z);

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
    world->report.count = 0;
    world->report.overflow = false;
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
    for (size_t i = 0; i < world->count; i++) {
        physics_body_t *other = &world->bodies[i];
        if (other->occupied && other->was_trigger)
            (void)physics_pair_changed(other, body, false);
    }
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
    world->report.count = 0;
    world->report.overflow = false;
    physics_sync_triggers(world);
    physics_integrate_all(world, positions, dt_s);
    physics_terrain_all(world, positions, terrain);
    physics_solve_all(world, positions);
    physics_triggers(world, positions, terrain);
    return physics_push(world, positions);
}

static bool physics_pair_changed(physics_body_t *body, size_t other, bool active)
{
    assert(other < PHYSICS_MAX_BODIES);
    uint32_t *word = &body->pairs[other / PHYSICS_WORD_BITS];
    uint32_t bit = UINT32_C(1) << (other % PHYSICS_WORD_BITS);
    bool before = (*word & bit) != 0;
    if (active)
        *word |= bit;
    else
        *word &= ~bit;
    return before != active;
}

static void physics_sync_triggers(physics_world_t *world)
{
    for (size_t i = 0; i < world->count; ++i) {
        physics_body_t *body = &world->bodies[i];
        if (!body->occupied || body->trigger == body->was_trigger)
            continue;
        if (body->trigger) {
            /* Last step's solid contacts are not sensor history or ground support. */
            memset(body->pairs, 0, sizeof(body->pairs));
            body->on_ground = false;
        }
        /* A trigger owns its pairs with solids. Two triggers use the lower slot.
         * Move just the pairs whose owner changes, including simultaneous swaps. */
        for (size_t j = 0; j < world->count; ++j) {
            physics_body_t *other = &world->bodies[j];
            if (!other->occupied || !other->was_trigger || i == j)
                continue;
            if (body->trigger) {
                if ((!other->trigger || i < j) && physics_pair_changed(other, i, false))
                    (void)physics_pair_changed(body, j, true);
            } else if (other->trigger && i < j && physics_pair_changed(body, j, false)) {
                (void)physics_pair_changed(other, i, true);
            }
        }
    }
}

static void physics_report(physics_world_t *world, size_t a, size_t b, physics_event_kind_t kind,
                           vec3_t normal, float approach_mps)
{
    physics_report_t *report = &world->report;
    if (report->count == PHYSICS_MAX_EVENTS) {
        report->overflow = true;
        return;
    }
    physics_event_t event = {
        .kind = kind,
        .a = {a, world->bodies[a].generation},
        .b = NN_REF_NONE,
        .normal = normal,
        .approach_mps = fmaxf(0, approach_mps)
    };
    if (b != NN_NONE)
        event.b = (nn_ref_t){b, world->bodies[b].generation};
    report->events[report->count++] = event;
}

static void physics_triggers(physics_world_t *world, const vec3_t *positions,
                             const terrain_t *terrain)
{
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *a = &world->bodies[i];
        if (!a->occupied || !a->trigger)
            continue;
        vec3_t position = positions[i];
        float ground = 0;
        bool inside = terrain != NULL &&
                      terrain_height(terrain, &ground, position.x, position.z) == TERRAIN_OK &&
                      physics_bottom(position, a) < ground;
        physics_trigger_pair(world, i, NN_NONE, inside);
        for (size_t j = 0; j < world->count; j++) {
            const physics_body_t *b = &world->bodies[j];
            if (!b->occupied || (b->trigger && j <= i))
                continue;
            physics_hit_t hit;
            physics_shape_pose_t first = {a, position};
            physics_shape_pose_t second = {b, positions[j]};
            bool overlap = physics_contact(&hit, first, second) && hit.penetration_m > 0;
            physics_trigger_pair(world, i, j, overlap);
        }
    }
}

static void physics_trigger_pair(physics_world_t *world, size_t a, size_t b, bool overlap)
{
    if (!physics_pair_changed(&world->bodies[a], b == NN_NONE ? a : b, overlap))
        return;
    physics_event_kind_t kind = overlap ? PHYSICS_TRIGGER_BEGIN : PHYSICS_TRIGGER_END;
    physics_report(world, a, b, kind, vec_zero(), 0);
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
        .trigger = desc.trigger,
        .was_trigger = desc.trigger,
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
    if (world == NULL || world->scene == NULL || world->count > PHYSICS_MAX_BODIES)
        return PHYSICS_ERR_ARG;
    if (dt_s <= 0.0f || !isfinite(dt_s))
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
        physics_body_t *body = &world->bodies[idx];
        if (!body->occupied)
            continue;
        body->was_trigger = body->trigger;
        if (!body->trigger)
            memset(body->pairs, 0, sizeof(body->pairs));
        physics_integrate_body(body, &positions[idx], world->gravity_mps2, dt_s);
    }
}

static void physics_terrain_all(physics_world_t *world, vec3_t *positions,
                                const terrain_t *terrain)
{
    if (terrain == NULL)
        return;
    for (size_t idx = 0; idx < world->count; idx++) {
        if (world->bodies[idx].occupied && !world->bodies[idx].trigger)
            physics_resolve_terrain(world, idx, &positions[idx], terrain);
    }
}

static void physics_solve_all(physics_world_t *world, vec3_t *positions)
{
    for (size_t iter = 0; iter < (size_t)PHYSICS_SOLVE_ITERS; iter++)
        physics_solve_pass(world, positions);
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

static void physics_resolve_terrain(physics_world_t *world, size_t index, vec3_t *position,
                                    const terrain_t *terrain)
{
    physics_body_t *body = &world->bodies[index];
    float ground = 0.0f;

    if (terrain_height(terrain, &ground, position->x, position->z) != TERRAIN_OK)
        return;
    float sink = ground - physics_bottom(*position, body);
    if (sink <= 0.0f && (sink < -PHYSICS_SLOP_M || body->velocity_mps.y > 0))
        return;
    vec3_t normal = vec_up();
    if (terrain_normal(terrain, &normal, position->x, position->z) != TERRAIN_OK)
        return;
    bool vertical = normal.y < PHYSICS_NORMAL_Y_MIN;
    if (physics_pair_changed(body, index, true)) {
        vec3_t response = vertical ? vec_up() : normal;
        physics_report(world, index, NN_NONE, PHYSICS_CONTACT, response,
                       -vec_dot(body->velocity_mps, response));
    }
    if (sink <= 0.0f) {
        body->on_ground = true;
        return;
    }
    if (vertical) {
        position->y += sink;
        if (body->velocity_mps.y < 0.0f)
            body->velocity_mps.y = 0.0f;
        body->on_ground = true;
        return;
    }
    *position = vec_add(*position, vec_scale(normal, sink / normal.y));
    float into = vec_dot(body->velocity_mps, normal);
    if (into < 0.0f)
        body->velocity_mps = vec_sub(body->velocity_mps, vec_scale(normal, into));
    body->on_ground = true;
    assert(physics_bottom(*position, body) + PHYSICS_SLOP_M >= ground - PHYSICS_SLOP_M);
}

static void physics_solve_pass(physics_world_t *world, vec3_t *positions)
{
    assert(world != NULL && positions != NULL);
    for (size_t first = 0; first < world->count; first++) {
        if (world->bodies[first].occupied && !world->bodies[first].trigger)
            physics_solve_neighbors(world, positions, first);
    }
}

static void physics_solve_neighbors(physics_world_t *world, vec3_t *positions, size_t first)
{
    assert(world != NULL && positions != NULL && first < world->count);
    physics_participant_t a = { .body = &world->bodies[first], .position = &positions[first] };
    for (size_t next = first + 1; next < world->count; next++) {
        if (!world->bodies[next].occupied || world->bodies[next].trigger)
            continue;
        physics_participant_t b = { .body = &world->bodies[next], .position = &positions[next] };
        physics_solve_pair(world, a, b);
    }
}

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

static void physics_solve_pair(physics_world_t *world, physics_participant_t a,
                               physics_participant_t b)
{
    assert(a.body != NULL && b.body != NULL);
    assert(a.position != NULL && b.position != NULL);
    physics_hit_t hit = {0};

    physics_shape_pose_t first = { .body = a.body, .position = *a.position };
    physics_shape_pose_t second = { .body = b.body, .position = *b.position };
    if (!physics_contact(&hit, first, second))
        return;
    size_t slot_b = (size_t)(b.body - world->bodies);
    if (physics_pair_changed(a.body, slot_b, true)) {
        size_t slot_a = (size_t)(a.body - world->bodies);
        vec3_t closing = vec_sub(a.body->velocity_mps, b.body->velocity_mps);
        physics_report(world, slot_a, slot_b, PHYSICS_CONTACT, hit.normal,
                       vec_dot(closing, hit.normal));
    }
    physics_separate(a, b, hit);
    float restitution = a.body->restitution < b.body->restitution
                      ? a.body->restitution : b.body->restitution;
    physics_apply_impulse(a.body, b.body, hit.normal, restitution);
    physics_apply_friction(a.body, b.body, hit.normal);
    physics_mark_ground(a.body, b.body, hit.normal);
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
    vec3_t delta = vec_sub(b.position, a.position);
    vec3_t reach = vec_add(a.body->half_m, b.body->half_m);
    physics_axis_t x = physics_overlap_axis(delta.x, reach.x, vec_make(1.0f, 0.0f, 0.0f));
    physics_axis_t y = physics_overlap_axis(delta.y, reach.y, vec_up());
    physics_axis_t z = physics_overlap_axis(delta.z, reach.z, vec_make(0.0f, 0.0f, 1.0f));

    if (x.overlap <= 0.0f || y.overlap <= 0.0f || z.overlap <= 0.0f)
        return false;
    *out = physics_shallowest(x, y, z);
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

static physics_axis_t physics_overlap_axis(float delta, float reach, vec3_t positive)
{
    return (physics_axis_t){ .overlap = reach - fabsf(delta),
                             .normal = delta >= 0 ? positive : vec_scale(positive, -1.0f) };
}

static physics_hit_t physics_shallowest(physics_axis_t x, physics_axis_t y, physics_axis_t z)
{
    physics_hit_t hit = { .normal = x.normal, .penetration_m = x.overlap };
    if (y.overlap < hit.penetration_m) {
        hit.normal = y.normal;
        hit.penetration_m = y.overlap;
    }
    if (z.overlap < hit.penetration_m) {
        hit.normal = z.normal;
        hit.penetration_m = z.overlap;
    }
    return hit;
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
