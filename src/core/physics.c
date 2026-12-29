/* physics.c: owns root-body integration, terrain contact, and pair response. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "generation.h"
#include "nn3d/id.h"
#include "nn3d/physics.h"
#include "nn3d/spatial.h"

enum {
    PHYSICS_SOLVE_ITERS = 4,
    PHYSICS_INDEX_MIN = 16,
    /* Bound the optional scratch to 12 KiB on the default WebAssembly stack. */
    PHYSICS_INDEX_LIMIT = 256,
    PHYSICS_INDEX_SLOTS = NN3D_PHYSICS_MAX_BODIES < PHYSICS_INDEX_LIMIT ?
                          NN3D_PHYSICS_MAX_BODIES : PHYSICS_INDEX_LIMIT,
    PHYSICS_DENSE_TESTS_PER_SLOT = 4
};

/* Include rounding when adding radii, subtracting centres and computing closest points. */
static const float PHYSICS_BOUNDS_ERROR = 8 * FLT_EPSILON;

static const float PHYSICS_PI = 3.14159265f;
static const float PHYSICS_HALF_PI = 1.57079633f;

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

/* A box projection keeps the unsigned axis until all three projections overlap. */
typedef struct {
    vec3_t positive;
    float delta_m;
    float overlap_m;
} physics_axis_t;

/* Each candidate starts at the same centre and borrows the static box positions. */
typedef struct {
    const physics_world_t *world;
    const vec3_t *positions;
    vec3_t before;
} physics_step_query_t;

/* A step needs a reachable floor and room for the original foot-to-head span. */
typedef struct {
    float foot;
    float head;
    float floor;
    float ceiling;
    bool supported;
    bool blocked;
} physics_clearance_t;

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

/* Shared only for the duration of a full step. NULL tree selects the linear path. */
typedef struct {
    const terrain_t *terrain;
    spatial_t *tree;
    size_t dense_limit;
} physics_search_t;

/* Finds the first vacancy or the append position. */
static size_t physics_find_free_slot(const physics_world_t *world);

/* Installs a new allocation in caller-owned slot storage. A zero generation is reserved. */
static void physics_fill_body(physics_body_t *body, nn_ref_t node, uint64_t generation,
                              physics_desc_t desc);

/* Excludes trailing vacancies from the iteration range. */
static void physics_trim_slots(physics_world_t *world);

/* Copy the active slots, making every peer a fixed obstacle with no velocity. */
static void physics_copy_peers(const physics_world_t *world, physics_world_t *scratch,
                               size_t player);

/* Resolve the selected body's pairs in the same slot order as a full step. */
static void physics_solve_player(physics_world_t *scratch, vec3_t *positions, size_t player,
                                 const terrain_t *terrain);

/* Recover the index of an occupied body borrowed from this world's array. */
static size_t physics_body_index(const physics_world_t *world, const physics_body_t *body);

/* Set one pair bit and report a transition. The diagonal represents terrain. */
static bool physics_set_pair(physics_world_t *world, size_t a, size_t b, bool active);

/* A trigger owns its pairs with solids. Two triggers use the lower slot. */
static bool physics_is_pair_owner(const physics_world_t *world, size_t a, size_t b);

/* Transfer overlaps first, then commit trigger roles and clear solid contact rows. */
static void physics_sync_triggers(physics_world_t *world);

/* Reconcile a role change while all previous trigger flags are still available. */
static void physics_transfer_pairs(physics_world_t *world, size_t index);

/* Transfer the overlap only if it existed on the previous tick. */
static void physics_move_pair(physics_world_t *world, size_t from, size_t to);

/* Append a generation-safe report entry without interrupting the solver on overflow. */
static void physics_report(physics_world_t *world, size_t a, size_t b, physics_event_t event);

/* Capture only the first approach speed, before an impulse or a terrain correction. */
static void physics_report_contact(physics_world_t *world, size_t a, size_t b, vec3_t normal);

/* Sample trigger overlaps at the solved poses, once per pair including trigger pairs. */
static void physics_triggers(physics_world_t *world, const vec3_t *positions,
                             const terrain_t *terrain);

/* A trigger penetrates terrain when its bottom is strictly below the sampled surface. */
static bool physics_is_below_ground(const physics_body_t *body, vec3_t position,
                                    const terrain_t *terrain);

/* Ignore tangencies when sampling trigger pairs, including two static shapes. */
static void physics_trigger_neighbors(physics_world_t *world, const vec3_t *positions,
                                      size_t index);

/* Emit only transitions between consecutive overlap samples. */
static void physics_trigger_pair(physics_world_t *world, size_t a, size_t b, bool overlap);

/* Rejects a NULL world or a body index past the end. */
static physics_status_t physics_validate_body(const physics_world_t *world, size_t body);

/* Rejects a step that cannot run. */
static physics_status_t physics_validate_step(const physics_world_t *world, float dt_s);

/* Fills the position array from a borrowed world. Invalid roots fail before integration. */
static physics_status_t physics_pull(const physics_world_t *world, vec3_t *positions);

/* Reads the current centre from a borrowed scene into a required output.
 * Returns PHYSICS_ERR_SCENE for a stale reference or a parented node. */
static physics_status_t physics_read_root(const scene_t *scene, vec3_t *out, nn_ref_t ref);

/* Applies the required solved positions to a borrowed world. Propagates scene write errors. */
static physics_status_t physics_push(physics_world_t *world, const vec3_t *positions);

/* Spend a queued landing impulse once and clear the per-step movement requests. */
static void physics_finish_motion(physics_body_t *body);

/* Writes the centre of a resolved root in the borrowed scene, preserving its pose mode.
 * Returns PHYSICS_ERR_SCENE if the scene rejects the write. */
static physics_status_t physics_write_root(scene_t *scene, size_t slot, vec3_t position);

/* Advance one dynamic or static member with its normal movement and step requests. */
static void physics_integrate_one(physics_world_t *world, vec3_t *positions, size_t idx,
                                  float dt_s);

/* Integrates every body. */
static void physics_integrate_all(physics_world_t *world, vec3_t *positions, float dt_s);

/* Positive for an overlapping footprint. Boxes use a binary test. The squared margin
 * for a sphere also tells whether the centre is moving closer to a riser. */
static float physics_box_overlap(const physics_body_t *body, vec3_t centre, vec3_t half,
                                 vec3_t box);

/* Stop only the blocked horizontal components. A side alone never grants support. */
static void physics_step_boxes(physics_body_t *body, vec3_t *after, physics_step_query_t query);

/* Try the larger horizontal component first on a diagonal, breaking ties on X. */
static bool physics_try_slide(physics_body_t *body, vec3_t *after, physics_step_query_t query);

/* Commit the candidate floor only if the entire footprint fits underneath the ceiling. */
static bool physics_try_step(physics_body_t *body, vec3_t *after, physics_step_query_t query);

/* Restrict available space for one candidate using the start and end overlap with a box. */
static void physics_probe_box(physics_clearance_t *space, physics_shape_pose_t start,
                              vec3_t end, physics_shape_pose_t box);

/* Follow nearby walkable ground or resolve only the inward velocity on a steep slope. */
static void physics_walk_ground(physics_world_t *world, physics_participant_t actor,
                                const terrain_t *terrain, float sink);

/* Keep speed along walkable ground. A steep face can carry lateral motion or a slide. */
static vec3_t physics_ground_velocity(const physics_body_t *body, bool follow, bool steep);

/* Integrates one body. Clears its acceleration. */
static void physics_integrate_body(physics_body_t *body, vec3_t *position, vec3_t gravity,
                                   float dt_s);

/* Limits horizontal speed when the body asks for a cap. */
static void physics_clamp_horizontal(physics_body_t *body);

/* Keep a dynamic collider inside its configured rectangle, including after separation. */
static void physics_confine(physics_body_t *body, vec3_t *position);

/* Preserve inward motion. If the body exactly fills this axis, both directions stop. */
static void physics_confine_axis(float *position, float *speed, float low, float high);

/* Damps horizontal speed while coasting on the ground. */
static void physics_damp_ground(physics_body_t *body, float dt_s);

/* Resolves dynamic bodies against the heightfield. NULL terrain skips this. */
static void physics_terrain_all(physics_world_t *world, vec3_t *positions,
                                const terrain_t *terrain);

/* Corrects height at the body's centre and removes velocity into the slope. */
static void physics_resolve_terrain(physics_world_t *world, vec3_t *position, size_t index,
                                    const terrain_t *terrain);

/* Lowest point of the shape. */
static float physics_bottom(vec3_t position, const physics_body_t *body);

/* Solves pair contacts and repairs any resulting terrain penetration. */
static void physics_solve_all(physics_world_t *world, vec3_t *positions,
                              const terrain_t *terrain);

/* Conservative world bounds, including a floor for underflow in squared distances. */
static spatial_box_t physics_box(physics_participant_t part);

/* Refit one live slot. A non-finite result switches the rest of the step to linear. */
static void physics_refit(physics_search_t *search, size_t slot, spatial_box_t box);

/* One sequential pass over unique pairs. */
static void physics_solve_pass(physics_world_t *world, vec3_t *positions, physics_search_t *search);

/* Solves each occupied pair whose first slot is first. */
static void physics_solve_neighbors(physics_world_t *world, vec3_t *positions, size_t first,
                                    physics_search_t *search);

/* Separates one overlapping pair and applies an impulse. True on contact. */
static bool physics_solve_pair(physics_world_t *world, physics_participant_t a,
                               physics_participant_t b, const terrain_t *terrain);

/* Rechecks the floor only when separation could have pushed the body into it. */
static void physics_recheck_terrain(physics_world_t *world, physics_participant_t part,
                                    vec3_t before, const terrain_t *terrain);

/* True when the shapes overlap. Normal points from A toward B. */
static bool physics_contact(physics_hit_t *out, physics_shape_pose_t a,
                            physics_shape_pose_t b);

/* Sphere versus sphere. */
static bool physics_sphere_sphere(physics_hit_t *out, physics_shape_pose_t a,
                                  physics_shape_pose_t b);

/* AABB versus AABB. */
static bool physics_aabb_aabb(physics_hit_t *out, physics_shape_pose_t a,
                              physics_shape_pose_t b);

/* Projects the box pair onto one positive unit axis. */
static physics_axis_t physics_overlap_axis(float delta_m, float reach_m, vec3_t positive);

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
    world->report.count = 0;
    world->report.overflow = false;
    world->report.pair_tests = 0;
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
            (void)physics_set_pair(world, i, body, false);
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

physics_status_t physics_rebound(physics_kinematic_t *motion, const physics_volume_t *volume)
{
    if (!motion || !volume)
        return PHYSICS_ERR_ARG;
    physics_bounds_t box = volume->horizontal;
    vec3_t p = motion->position;
    if (!isfinite(box.min_x) || !isfinite(box.max_x) || box.min_x > box.max_x ||
        !isfinite(box.min_z) || !isfinite(box.max_z) || box.min_z > box.max_z ||
        !isfinite(volume->min_y) || !isfinite(volume->max_y) || volume->min_y > volume->max_y ||
        !isfinite(volume->restitution) || volume->restitution < 0 || volume->restitution > 1 ||
        !isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z) || !isfinite(motion->yaw_rad) ||
        !isfinite(motion->pitch_rad) || fabsf(motion->pitch_rad) > PHYSICS_HALF_PI ||
        !isfinite(motion->speed_mps) || !isfinite(motion->vertical_mps))
        return PHYSICS_ERR_ARG;

    if (p.x < box.min_x || p.x > box.max_x) {
        motion->position.x = vec_clampf(p.x, box.min_x, box.max_x);
        motion->yaw_rad = -motion->yaw_rad;
    }
    if (p.z < box.min_z || p.z > box.max_z) {
        motion->position.z = vec_clampf(p.z, box.min_z, box.max_z);
        motion->yaw_rad = PHYSICS_PI - motion->yaw_rad;
    }
    if (p.y < volume->min_y || p.y > volume->max_y) {
        float inward = p.y < volume->min_y ? 1 : -1;
        motion->position.y = vec_clampf(p.y, volume->min_y, volume->max_y);
        float speed = inward * motion->speed_mps;
        if ((speed < 0 && motion->pitch_rad > 0) || (speed > 0 && motion->pitch_rad < 0))
            motion->pitch_rad = -motion->pitch_rad;
        if (inward * motion->vertical_mps < 0)
            motion->vertical_mps *= -volume->restitution;
    }
    return PHYSICS_OK;
}

physics_status_t physics_set_bounds(physics_world_t *world, size_t body,
                                    const physics_bounds_t *bounds)
{
    PHYSICS_TRY(physics_validate_body(world, body));
    physics_body_t *target = &world->bodies[body];
    if (!(target->inverse_mass > 0))
        return PHYSICS_ERR_ARG;
    if (bounds == NULL) {
        target->centre_bounds = (physics_bounds_t){0};
        target->bounded = false;
        return PHYSICS_OK;
    }
    if (!isfinite(bounds->min_x) || !isfinite(bounds->max_x) ||
        !isfinite(bounds->min_z) || !isfinite(bounds->max_z))
        return PHYSICS_ERR_ARG;
    bool box = target->shape == PHYSICS_SHAPE_AABB;
    float x = box ? target->half_m.x : target->radius_m;
    float z = box ? target->half_m.z : target->radius_m;
    if ((!box && target->shape != PHYSICS_SHAPE_SPHERE) ||
        !isfinite(x) || !isfinite(z) || x < 0 || z < 0)
        return PHYSICS_ERR_ARG;
    physics_bounds_t limits = {
        .min_x = bounds->min_x + x, .max_x = bounds->max_x - x,
        .min_z = bounds->min_z + z, .max_z = bounds->max_z - z
    };
    if (limits.min_x > limits.max_x || limits.min_z > limits.max_z)
        return PHYSICS_ERR_ARG;
    target->centre_bounds = limits;
    target->bounded = true;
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
    vec3_t positions[PHYSICS_MAX_BODIES] = {0};
    PHYSICS_TRY(physics_pull(world, positions));
    world->report.count = 0;
    world->report.overflow = false;
    world->report.pair_tests = 0;
    physics_sync_triggers(world);
    physics_integrate_all(world, positions, dt_s);
    physics_terrain_all(world, positions, terrain);
    physics_solve_all(world, positions, terrain);
    physics_triggers(world, positions, terrain);
    return physics_push(world, positions);
}

physics_status_t physics_step_single(physics_world_t *world, nn_ref_t ref,
                                     physics_step_context_t context, float dt_s)
{
    physics_world_t *scratch = context.scratch;
    if (scratch == NULL || scratch == world)
        return PHYSICS_ERR_ARG;
    PHYSICS_TRY(physics_validate_step(world, dt_s));
    size_t idx = NN_NONE;
    PHYSICS_TRY(physics_resolve_ref(world, &idx, ref));
    physics_body_t *live = &world->bodies[idx];
    if (live->trigger || !(live->inverse_mass > 0))
        return PHYSICS_ERR_ARG;
    vec3_t positions[PHYSICS_MAX_BODIES] = {0};
    PHYSICS_TRY(physics_pull(world, positions));
    physics_copy_peers(world, scratch, idx);
    physics_integrate_one(scratch, positions, idx, dt_s);
    if (context.terrain != NULL)
        physics_resolve_terrain(scratch, &positions[idx], idx, context.terrain);
    for (size_t pass = 0; pass < (size_t)PHYSICS_SOLVE_ITERS; ++pass)
        physics_solve_player(scratch, positions, idx, context.terrain);

    physics_body_t *body = &scratch->bodies[idx];
    physics_finish_motion(body);
    PHYSICS_TRY(physics_write_root(world->scene, body->node.slot, positions[idx]));
    /* A former trigger may still own a pair until the next full simulation tick. */
    memcpy(body->pairs, live->pairs, sizeof(body->pairs));
    *live = *body;
    return PHYSICS_OK;
}

static void physics_copy_peers(const physics_world_t *world, physics_world_t *scratch,
                               size_t player)
{
    assert(world && scratch && player < world->count);
    scratch->scene = world->scene;
    scratch->count = world->count;
    scratch->gravity_mps2 = world->gravity_mps2;
    scratch->report.count = 0;
    scratch->report.overflow = false;
    scratch->report.pair_tests = 0;
    memcpy(scratch->bodies, world->bodies, world->count * sizeof(physics_body_t));
    for (size_t i = 0; i < world->count; ++i) {
        physics_body_t *fixed = &scratch->bodies[i];
        if (i == player || !fixed->occupied)
            continue;
        fixed->inverse_mass = 0;
        fixed->velocity_mps = vec_zero();
        fixed->accel_mps2 = vec_zero();
    }
}

static void physics_solve_player(physics_world_t *scratch, vec3_t *positions, size_t player,
                                 const terrain_t *terrain)
{
    assert(scratch && positions && player < scratch->count);
    physics_participant_t self = {.body = &scratch->bodies[player], .position = &positions[player]};
    for (size_t i = 0; i < player; ++i) {
        physics_body_t *other = &scratch->bodies[i];
        if (!other->occupied || other->trigger)
            continue;
        physics_participant_t before = {.body = other, .position = &positions[i]};
        physics_solve_pair(scratch, before, self, terrain);
    }
    physics_search_t search = {.terrain = terrain};
    physics_solve_neighbors(scratch, positions, player, &search);
}

static size_t physics_body_index(const physics_world_t *world, const physics_body_t *body)
{
    assert(world != NULL && body != NULL && body->occupied);
    assert(body >= world->bodies && body < world->bodies + world->count);
    return (size_t)(body - world->bodies);
}

static bool physics_set_pair(physics_world_t *world, size_t a, size_t b, bool active)
{
    assert(world != NULL && a < world->count && (b == NN_NONE || b < world->count));
    physics_body_t *body = &world->bodies[a];
    size_t other = b == NN_NONE ? a : b;
    uint32_t *word = &body->pairs[other / PHYSICS_WORD_BITS];
    uint32_t bit = UINT32_C(1) << (other % PHYSICS_WORD_BITS);
    bool before = (*word & bit) != 0;
    if (active)
        *word |= bit;
    else
        *word &= ~bit;
    return before != active;
}

static bool physics_is_pair_owner(const physics_world_t *world, size_t a, size_t b)
{
    assert(world != NULL && a < world->count && b < world->count);
    return world->bodies[a].trigger && (a < b || !world->bodies[b].trigger);
}

static void physics_sync_triggers(physics_world_t *world)
{
    assert(world != NULL && world->count <= PHYSICS_MAX_BODIES);
    for (size_t i = 0; i < world->count; ++i) {
        const physics_body_t *body = &world->bodies[i];
        if (body->occupied && body->trigger != body->was_trigger)
            physics_transfer_pairs(world, i);
    }
    /* A previous owner may hand its row to a higher slot, or the other way round. */
    for (size_t i = 0; i < world->count; ++i) {
        physics_body_t *body = &world->bodies[i];
        if (!body->occupied)
            continue;
        body->was_trigger = body->trigger;
        if (!body->trigger)
            memset(body->pairs, 0, sizeof(body->pairs));
    }
}

static void physics_transfer_pairs(physics_world_t *world, size_t index)
{
    assert(world != NULL && index < world->count);
    physics_body_t *body = &world->bodies[index];
    assert(body->occupied && body->trigger != body->was_trigger);
    if (body->trigger) {
        /* Solid contacts never carry over as overlaps or ground support. */
        memset(body->pairs, 0, sizeof(body->pairs));
        body->on_ground = false;
    }
    for (size_t i = 0; i < world->count; ++i) {
        const physics_body_t *other = &world->bodies[i];
        if (!other->occupied || !other->was_trigger || index == i)
            continue;
        if (physics_is_pair_owner(world, index, i))
            physics_move_pair(world, i, index);
        else if (physics_is_pair_owner(world, i, index))
            physics_move_pair(world, index, i);
    }
}

static void physics_move_pair(physics_world_t *world, size_t from, size_t to)
{
    assert(from < world->count && to < world->count && from != to);
    bool active = physics_set_pair(world, from, to, false);
    if (active)
        (void)physics_set_pair(world, to, from, true);
}

static void physics_report(physics_world_t *world, size_t a, size_t b, physics_event_t event)
{
    assert(a < world->count && (b == NN_NONE || b < world->count));
    physics_report_t *report = &world->report;
    if (report->count == PHYSICS_MAX_EVENTS) {
        report->overflow = true;
        return;
    }
    event.a = (nn_ref_t){.slot = a, .generation = world->bodies[a].generation};
    event.b = NN_REF_NONE;
    if (b != NN_NONE)
        event.b = (nn_ref_t){.slot = b, .generation = world->bodies[b].generation};
    report->events[report->count] = event;
    report->count++;
}

static void physics_report_contact(physics_world_t *world, size_t a, size_t b, vec3_t normal)
{
    assert(a < world->count && (b == NN_NONE || b < world->count));
    physics_body_t *body = &world->bodies[a];
    bool first = physics_set_pair(world, a, b, true);
    if (!first)
        return;
    /* The terrain normal points out of the ground, pair normals point from a to b. */
    vec3_t closing = b == NN_NONE ? vec_scale(body->velocity_mps, -1)
                                  : vec_sub(body->velocity_mps, world->bodies[b].velocity_mps);
    physics_event_t event = {
        .kind = PHYSICS_CONTACT, .normal = normal,
        .approach_mps = fmaxf(0, vec_dot(closing, normal))
    };
    physics_report(world, a, b, event);
}

static void physics_triggers(physics_world_t *world, const vec3_t *positions,
                             const terrain_t *terrain)
{
    assert(world != NULL && positions != NULL);
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied || !body->trigger)
            continue;
        bool inside = physics_is_below_ground(body, positions[i], terrain);
        physics_trigger_pair(world, i, NN_NONE, inside);
        physics_trigger_neighbors(world, positions, i);
    }
}

static bool physics_is_below_ground(const physics_body_t *body, vec3_t position,
                                    const terrain_t *terrain)
{
    assert(body != NULL && body->trigger);
    if (terrain == NULL)
        return false;
    float ground = 0;
    terrain_status_t status = terrain_surface_height(terrain, &ground, position.x, position.z);
    return status == TERRAIN_OK && physics_bottom(position, body) < ground;
}

static void physics_trigger_neighbors(physics_world_t *world, const vec3_t *positions,
                                      size_t index)
{
    assert(index < world->count && world->bodies[index].trigger);
    physics_shape_pose_t a = {.body = &world->bodies[index], .position = positions[index]};
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied || !physics_is_pair_owner(world, index, i))
            continue;
        physics_hit_t hit = {0};
        physics_shape_pose_t b = {.body = body, .position = positions[i]};
        bool overlap = physics_contact(&hit, a, b) && hit.penetration_m > 0;
        physics_trigger_pair(world, index, i, overlap);
    }
}

static void physics_trigger_pair(physics_world_t *world, size_t a, size_t b, bool overlap)
{
    assert(a < world->count && world->bodies[a].trigger);
    bool changed = physics_set_pair(world, a, b, overlap);
    if (!changed)
        return;
    physics_event_t event = {.kind = overlap ? PHYSICS_TRIGGER_BEGIN : PHYSICS_TRIGGER_END};
    physics_report(world, a, b, event);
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
    assert(world != NULL && positions != NULL);
    assert(world->count <= PHYSICS_MAX_BODIES);
    for (size_t idx = 0; idx < world->count; idx++) {
        const physics_body_t *body = &world->bodies[idx];
        if (!body->occupied)
            continue;
        PHYSICS_TRY(physics_read_root(world->scene, &positions[idx], body->node));
    }
    return PHYSICS_OK;
}

static physics_status_t physics_read_root(const scene_t *scene, vec3_t *out, nn_ref_t ref)
{
    assert(scene != NULL && out != NULL);
    size_t slot = NN_NONE;
    scene_status_t status = scene_resolve_ref(scene, &slot, ref);
    if (status != SCENE_OK)
        return PHYSICS_ERR_SCENE;
    const scene_node_t *node = &scene->nodes[slot];
    if (!nn_is_none(node->parent))
        return PHYSICS_ERR_SCENE;
    /* A frame may run several fixed steps before rebuilding world matrices. */
    *out = node->pose == SCENE_POSE_MANUAL ? mat_translation(node->local) : node->position;
    return PHYSICS_OK;
}

static void physics_integrate_all(physics_world_t *world, vec3_t *positions, float dt_s)
{
    for (size_t idx = 0; idx < world->count; idx++) {
        if (world->bodies[idx].occupied)
            physics_integrate_one(world, positions, idx, dt_s);
    }
}

static void physics_integrate_one(physics_world_t *world, vec3_t *positions, size_t idx,
                                  float dt_s)
{
    assert(world && positions && idx < world->count);
    physics_body_t *body = &world->bodies[idx];
    physics_confine(body, &positions[idx]);
    physics_step_query_t query = {
        .world = world, .positions = positions, .before = positions[idx]
    };
    physics_integrate_body(body, &positions[idx], world->gravity_mps2, dt_s);
    physics_confine(body, &positions[idx]);
    if (!body->trigger && body->inverse_mass > 0 && body->motion.follow_ground &&
        (body->motion.step_height_m > 0 || body->motion.snap_m > 0))
        physics_step_boxes(body, &positions[idx], query);
}

static float physics_box_overlap(const physics_body_t *body, vec3_t centre, vec3_t half,
                                 vec3_t box)
{
    assert(body && body->occupied);
    float dx = fabsf(centre.x - box.x) - half.x;
    float dz = fabsf(centre.z - box.z) - half.z;
    if (body->shape == PHYSICS_SHAPE_AABB)
        return dx < body->half_m.x && dz < body->half_m.z ? 1.0f : 0.0f;
    dx = fmaxf(0, dx);
    dz = fmaxf(0, dz);
    return body->radius_m * body->radius_m - (dx * dx + dz * dz);
}

static void physics_step_boxes(physics_body_t *body, vec3_t *after, physics_step_query_t query)
{
    assert(body && after && body->motion.follow_ground);
    if (physics_try_step(body, after, query) || physics_try_slide(body, after, query))
        return;

    /* Keep the integrated height and vertical velocity unless we find a supporting floor. */
    after->x = query.before.x;
    after->z = query.before.z;
    body->velocity_mps.x = 0;
    body->velocity_mps.z = 0;
    (void)physics_try_step(body, after, query);
}

static bool physics_try_slide(physics_body_t *body, vec3_t *after, physics_step_query_t query)
{
    assert(body && after);
    vec3_t before = query.before;
    vec3_t delta = vec_sub(*after, before);
    if (delta.x == 0 || delta.z == 0)
        return false;
    bool along_x = fabsf(delta.x) >= fabsf(delta.z);
    vec3_t x = vec_make(after->x, after->y, before.z);
    vec3_t z = vec_make(before.x, after->y, after->z);
    vec3_t slides[] = {along_x ? x : z, along_x ? z : x};
    for (size_t i = 0; i < sizeof(slides) / sizeof(slides[0]); ++i) {
        if (!physics_try_step(body, &slides[i], query))
            continue;
        *after = slides[i];
        if (after->x == before.x)
            body->velocity_mps.x = 0;
        else
            body->velocity_mps.z = 0;
        return true;
    }
    return false;
}

static bool physics_try_step(physics_body_t *body, vec3_t *after, physics_step_query_t query)
{
    assert(body && after && query.world && query.positions);
    physics_shape_pose_t start = {.body = body, .position = query.before};
    float foot = physics_bottom(query.before, body);
    float height = query.before.y - foot;
    float head = query.before.y + height;
    physics_clearance_t space = {
        .foot = foot, .head = head,
        .floor = foot - fmaxf(body->motion.snap_m, PHYSICS_GAP_MIN),
        .ceiling = head + body->motion.step_height_m
    };
    const physics_world_t *world = query.world;
    for (size_t i = 0; i < world->count; ++i) {
        const physics_body_t *other = &world->bodies[i];
        if (!other->occupied || other->trigger || other->inverse_mass > 0 ||
            other->shape != PHYSICS_SHAPE_AABB)
            continue;
        physics_shape_pose_t box = {.body = other, .position = query.positions[i]};
        physics_probe_box(&space, start, *after, box);
        if (space.blocked)
            return false;
    }
    if (!space.supported)
        return true;
    if (head + (space.floor - foot) > space.ceiling + PHYSICS_GAP_MIN)
        return false;
    after->y = space.floor + height;
    body->velocity_mps.y = 0;
    body->on_ground = true;
    body->ground_normal = vec_up();
    return true;
}

static void physics_probe_box(physics_clearance_t *space, physics_shape_pose_t start,
                              vec3_t end, physics_shape_pose_t box)
{
    assert(space && start.body && box.body);
    assert(box.body->shape == PHYSICS_SHAPE_AABB);
    const physics_body_t *body = start.body;
    vec3_t half = box.body->half_m;
    float top = box.position.y + half.y;
    float bottom = box.position.y - half.y;
    float initial = physics_box_overlap(body, start.position, half, box.position);
    float final = physics_box_overlap(body, end, half, box.position);
    if (bottom >= space->head - PHYSICS_GAP_MIN) {
        if (initial > 0 || final > 0)
            space->ceiling = fminf(space->ceiling, bottom);
        return;
    }
    if (final <= 0 || top < space->floor)
        return;

    /* A sphere overhanging a riser only climbs or blocks when moving into the edge. */
    float rise = top - space->foot;
    if (body->shape == PHYSICS_SHAPE_SPHERE && rise > PHYSICS_SLOP_M && final <= initial)
        return;
    if (rise <= body->motion.step_height_m + PHYSICS_GAP_MIN) {
        space->floor = top;
        space->supported = true;
        return;
    }
    space->blocked = final > initial && body->motion.step_height_m > 0;
}

static void physics_walk_ground(physics_world_t *world, physics_participant_t actor,
                                const terrain_t *terrain, float sink)
{
    physics_body_t *body = actor.body;
    vec3_t *position = actor.position;
    assert(world && body && position && terrain);
    bool follow = body->motion.follow_ground && !body->on_ground;
    float reach = follow ? fmaxf(PHYSICS_SLOP_M, body->motion.snap_m) : PHYSICS_SLOP_M;
    if (sink < -reach || (!follow && sink <= 0 && body->velocity_mps.y > 0))
        return;
    vec3_t normal = vec_up();
    if (terrain_normal(terrain, &normal, position->x, position->z) != TERRAIN_OK)
        return;
    bool steep = normal.y < body->motion.walkable_y;
    if (steep && sink < -PHYSICS_SLOP_M)
        return;
    physics_report_contact(world, physics_body_index(world, body), NN_NONE, normal);
    body->ground_normal = normal;
    body->on_ground = !steep;
    position->y += sink;
    body->velocity_mps = physics_ground_velocity(body, follow, steep);
    physics_confine(body, position);
}

static vec3_t physics_ground_velocity(const physics_body_t *body, bool follow, bool steep)
{
    assert(body && body->ground_normal.y > 0);
    vec3_t normal = body->ground_normal;
    vec3_t velocity = body->velocity_mps;
    float into = vec_dot(velocity, normal);
    vec3_t tangent = vec_sub(velocity, vec_scale(normal, into));
    if (follow && !steep && body->motion.walkable_y > 0)
        return vec_scale(vec_normalize(tangent), vec_length(velocity));
    if (into >= 0)
        return velocity;
    /* Projecting a grounded approach onto a steep face can launch the walker.
     * Keep motion across the slope. Actual jumps have already released follow. */
    if (follow && steep && tangent.y > 0) {
        vec3_t across = vec_normalize(vec_cross(vec_up(), normal));
        return vec_scale(across, vec_dot(velocity, across));
    }
    return tangent;
}

static void physics_terrain_all(physics_world_t *world, vec3_t *positions,
                                const terrain_t *terrain)
{
    if (terrain == NULL)
        return;
    for (size_t idx = 0; idx < world->count; idx++) {
        const physics_body_t *body = &world->bodies[idx];
        if (body->occupied && !body->trigger && body->inverse_mass > 0)
            physics_resolve_terrain(world, &positions[idx], idx, terrain);
    }
}

static void physics_solve_all(physics_world_t *world, vec3_t *positions,
                              const terrain_t *terrain)
{
    spatial_box_t storage[SPATIAL_BOXES_PER_SLOT * PHYSICS_INDEX_SLOTS];
    spatial_t tree = {0};
    physics_search_t search = {.terrain = terrain};
    if (world->count >= PHYSICS_INDEX_MIN &&
        spatial_init(&tree, storage, sizeof(storage) / sizeof(storage[0]), world->count) ==
            SPATIAL_OK) {
        search.tree = &tree;
        for (size_t i = 0; search.tree && i < world->count; ++i) {
            physics_participant_t part = {&world->bodies[i], &positions[i]};
            if (part.body->occupied && !part.body->trigger)
                physics_refit(&search, i, physics_box(part));
        }
    }
    for (size_t iter = 0; iter < (size_t)PHYSICS_SOLVE_ITERS; iter++) {
        search.dense_limit = world->report.pair_tests + PHYSICS_DENSE_TESTS_PER_SLOT * world->count;
        physics_solve_pass(world, positions, &search);
    }
}

static physics_status_t physics_push(physics_world_t *world, const vec3_t *positions)
{
    assert(world != NULL && positions != NULL);
    assert(world->count <= PHYSICS_MAX_BODIES);
    for (size_t idx = 0; idx < world->count; idx++) {
        if (!world->bodies[idx].occupied)
            continue;
        /* Sloped terrain and pair impulses can add horizontal speed after integration. */
        physics_finish_motion(&world->bodies[idx]);
        /* physics_pull resolved every live reference. No step phase changes membership. */
        size_t slot = world->bodies[idx].node.slot;
        PHYSICS_TRY(physics_write_root(world->scene, slot, positions[idx]));
    }
    return PHYSICS_OK;
}

static void physics_finish_motion(physics_body_t *body)
{
    assert(body && body->occupied);
    physics_clamp_horizontal(body);
    body->landing_jump = body->on_ground && body->motion.landing_mps > 0;
    if (body->landing_jump) {
        body->velocity_mps.y = body->motion.landing_mps;
        body->on_ground = false;
    }
    body->motion = (physics_motion_t){0};
}

static physics_status_t physics_write_root(scene_t *scene, size_t slot, vec3_t position)
{
    assert(scene != NULL && slot < scene->count);
    const scene_node_t *node = &scene->nodes[slot];
    assert(node->occupied && nn_is_none(node->parent));
    scene_status_t status = SCENE_OK;
    if (node->pose == SCENE_POSE_MANUAL) {
        mat4_t local = mat_replace_translation(node->local, position);
        status = scene_set_local(scene, slot, local);
    } else {
        status = scene_set_position(scene, slot, position);
    }
    return status == SCENE_OK ? PHYSICS_OK : PHYSICS_ERR_SCENE;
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
    body->ground_normal = vec_zero();
    if (!body->motion.own_friction)
        physics_damp_ground(body, dt_s);
    if (body->motion.gravity_scale > 0)
        gravity = vec_scale(gravity, body->motion.gravity_scale);
    vec3_t accel = vec_add(body->accel_mps2, gravity);
    if (grounded && accel.y < 0.0f)
        accel.y = 0.0f;
    body->on_ground = false;
    body->velocity_mps = vec_add(body->velocity_mps, vec_scale(accel, dt_s));
    physics_clamp_horizontal(body);
    *position = vec_add(*position, vec_scale(body->velocity_mps, dt_s));
    body->accel_mps2 = vec_zero();
}

static void physics_resolve_terrain(physics_world_t *world, vec3_t *position, size_t index,
                                    const terrain_t *terrain)
{
    physics_body_t *body = &world->bodies[index];
    float ground = 0.0f;
    if (terrain_surface_height(terrain, &ground, position->x, position->z) != TERRAIN_OK)
        return;
    float sink = ground - physics_bottom(*position, body);
    if (body->motion.walkable_y > 0 || body->motion.snap_m > 0) {
        physics_participant_t actor = { .body = body, .position = position };
        physics_walk_ground(world, actor, terrain, sink);
        return;
    }
    if (sink <= 0.0f && (sink < -PHYSICS_SLOP_M || body->velocity_mps.y > 0.0f))
        return;
    vec3_t normal = vec_up();
    bool vertical = terrain_normal(terrain, &normal, position->x, position->z) != TERRAIN_OK ||
                    normal.y < PHYSICS_NORMAL_Y_MIN;
    physics_report_contact(world, index, NN_NONE, vertical ? vec_up() : normal);
    body->on_ground = true;
    if (sink <= 0.0f)
        return;
    /* Moving along a smoothed normal can shift the centre onto a higher triangle. */
    position->y += sink;
    if (vertical) {
        if (body->velocity_mps.y < 0.0f)
            body->velocity_mps.y = 0.0f;
        return;
    }
    float into = vec_dot(body->velocity_mps, normal);
    if (into < 0.0f) {
        body->velocity_mps = vec_sub(body->velocity_mps, vec_scale(normal, into));
        physics_confine(body, position);
    }
    assert(physics_bottom(*position, body) + PHYSICS_SLOP_M >= ground - PHYSICS_SLOP_M);
}

static spatial_box_t physics_box(physics_participant_t part)
{
    assert(part.body && part.position);
    float r = part.body->radius_m;
    vec3_t h = part.body->shape == PHYSICS_SHAPE_AABB ? part.body->half_m : vec_make(r, r, r);
    vec3_t p = *part.position;
    /* A tiny nonzero displacement can square to zero in the narrow phase. */
    float floor_m = sqrtf(FLT_MIN);
    h.x += (fabsf(p.x) + h.x) * PHYSICS_BOUNDS_ERROR + floor_m;
    h.y += (fabsf(p.y) + h.y) * PHYSICS_BOUNDS_ERROR + floor_m;
    h.z += (fabsf(p.z) + h.z) * PHYSICS_BOUNDS_ERROR + floor_m;
    return (spatial_box_t){vec_sub(p, h), vec_add(p, h)};
}

static void physics_refit(physics_search_t *search, size_t slot, spatial_box_t box)
{
    assert(search);
    if (search->tree && spatial_set(search->tree, slot, &box) != SPATIAL_OK)
        search->tree = NULL;
}

static void physics_solve_pass(physics_world_t *world, vec3_t *positions, physics_search_t *search)
{
    assert(world != NULL && positions != NULL);
    for (size_t first = 0; first < world->count; first++) {
        if (world->bodies[first].occupied && !world->bodies[first].trigger)
            physics_solve_neighbors(world, positions, first, search);
    }
}

static void physics_solve_neighbors(physics_world_t *world, vec3_t *positions, size_t first,
                                    physics_search_t *search)
{
    assert(world != NULL && positions != NULL && first < world->count);
    physics_participant_t a = { .body = &world->bodies[first], .position = &positions[first] };
    spatial_box_t query = {0};
    if (search->tree)
        query = physics_box(a);
    size_t next = first + 1;
    for (; search->tree && next < world->count; next++) {
        next = spatial_next(search->tree, query, next);
        if (next == NN_NONE)
            return;
        physics_participant_t b = { .body = &world->bodies[next], .position = &positions[next] };
        bool hit = physics_solve_pair(world, a, b, search->terrain);
        if (world->report.pair_tests > search->dense_limit) {
            search->tree = NULL;
        } else if (hit && (a.body->inverse_mass > 0 || b.body->inverse_mass > 0)) {
            /* Separation, confinement and terrain may move either participant.
             * Re-query only the unvisited suffix, preserving sequential solver order. */
            query = physics_box(a);
            physics_refit(search, first, query);
            physics_refit(search, next, physics_box(b));
        }
    }
    /* Small worlds, dense passes and isolated player replay use a direct scan. */
    for (; next < world->count; next++) {
        if (!world->bodies[next].occupied || world->bodies[next].trigger)
            continue;
        physics_participant_t b = { .body = &world->bodies[next], .position = &positions[next] };
        physics_solve_pair(world, a, b, search->terrain);
    }
}

static void physics_confine(physics_body_t *body, vec3_t *position)
{
    assert(body && body->occupied && position);
    if (!body->bounded || body->inverse_mass == 0)
        return;
    physics_bounds_t limits = body->centre_bounds;
    physics_confine_axis(&position->x, &body->velocity_mps.x, limits.min_x, limits.max_x);
    physics_confine_axis(&position->z, &body->velocity_mps.z, limits.min_z, limits.max_z);
}

static void physics_confine_axis(float *position, float *speed, float low, float high)
{
    assert(position && speed && low <= high);
    if (*position <= low) {
        *position = low;
        if (*speed < 0)
            *speed = 0;
    }
    if (*position >= high) {
        *position = high;
        if (*speed > 0)
            *speed = 0;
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

static bool physics_solve_pair(physics_world_t *world, physics_participant_t a,
                               physics_participant_t b, const terrain_t *terrain)
{
    assert(a.body != NULL && b.body != NULL);
    assert(a.position != NULL && b.position != NULL);
    physics_hit_t hit = {0};

    physics_shape_pose_t first = { .body = a.body, .position = *a.position };
    physics_shape_pose_t second = { .body = b.body, .position = *b.position };
    world->report.pair_tests++;
    if (!physics_contact(&hit, first, second))
        return false;
    size_t slot_a = physics_body_index(world, a.body);
    size_t slot_b = physics_body_index(world, b.body);
    physics_report_contact(world, slot_a, slot_b, hit.normal);
    physics_separate(a, b, hit);
    float restitution = a.body->restitution < b.body->restitution
                      ? a.body->restitution : b.body->restitution;
    physics_apply_impulse(a.body, b.body, hit.normal, restitution);
    physics_apply_friction(a.body, b.body, hit.normal);
    physics_mark_ground(a.body, b.body, hit.normal);
    physics_confine(a.body, a.position);
    physics_confine(b.body, b.position);
    if (terrain != NULL && hit.penetration_m > PHYSICS_SLOP_M) {
        physics_recheck_terrain(world, a, first.position, terrain);
        physics_recheck_terrain(world, b, second.position, terrain);
    }
    return true;
}

static void physics_recheck_terrain(physics_world_t *world, physics_participant_t part,
                                    vec3_t before, const terrain_t *terrain)
{
    assert(part.body != NULL && part.position != NULL);
    assert(terrain != NULL);
    if (part.body->inverse_mass == 0)
        return;
    vec3_t after = *part.position;
    if (after.x != before.x || after.z != before.z || after.y < before.y) {
        size_t index = physics_body_index(world, part.body);
        physics_resolve_terrain(world, part.position, index, terrain);
    }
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
    if ((a->motion.own_friction && normal.y <= -PHYSICS_GROUND_Y) ||
        (b->motion.own_friction && normal.y >= PHYSICS_GROUND_Y))
        return;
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
    assert(out != NULL);
    vec3_t delta = vec_sub(b.position, a.position);
    vec3_t reach = vec_add(a.body->half_m, b.body->half_m);
    physics_axis_t x = physics_overlap_axis(delta.x, reach.x, (vec3_t){1, 0, 0});
    if (x.overlap_m <= 0)
        return false;
    physics_axis_t y = physics_overlap_axis(delta.y, reach.y, (vec3_t){0, 1, 0});
    if (y.overlap_m <= 0)
        return false;
    physics_axis_t z = physics_overlap_axis(delta.z, reach.z, (vec3_t){0, 0, 1});
    if (z.overlap_m <= 0)
        return false;

    /* Preserve X, Y, Z tie order and the sign of zero on a negative normal. */
    physics_axis_t best = y.overlap_m < x.overlap_m ? y : x;
    if (z.overlap_m < best.overlap_m)
        best = z;
    out->penetration_m = best.overlap_m;
    out->normal = vec_scale(best.positive, best.delta_m >= 0 ? 1.0f : -1.0f);
    return true;
}

static physics_axis_t physics_overlap_axis(float delta_m, float reach_m, vec3_t positive)
{
    assert(vec_dot(positive, positive) == 1);
    return (physics_axis_t){
        .positive = positive,
        .delta_m = delta_m,
        .overlap_m = reach_m - fabsf(delta_m)
    };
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
