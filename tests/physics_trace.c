/* Run this public client against both solver builds and compare stdout byte for byte.
 * Each line hashes one completed tick. Keep random draws independent of solver results. */

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

#include "nn3d/replay.h"

enum {
    TRACE_GRID = 17,
    TRACE_TICKS = 48,
    TRACE_REFILL = TRACE_TICKS / 2,
    TRACE_KICK_PERIOD = 8,
    TRACE_ROWS = 8,
    TRACE_MIN = 32,
    TRACE_CAP_TICKS = 2,
    TRACE_SHIFT = 8
};

typedef enum {
    TRACE_SPARSE,
    TRACE_PACKED,
    TRACE_SHUFFLED,
    TRACE_HOLES,
    TRACE_TANGENT,
    TRACE_SCALE,
    TRACE_PUSH_FIRST,
    TRACE_PUSH_LATER,
    TRACE_XY,
    TRACE_YZ,
    TRACE_LAYOUTS
} trace_layout_t;

typedef enum { TRACE_AIR, TRACE_FLAT, TRACE_HILLS, TRACE_GROUNDS } trace_ground_t;

typedef struct {
    scene_t scene;
    physics_world_t world;
    float heights[TRACE_GRID * TRACE_GRID];
    size_t order[PHYSICS_MAX_BODIES];
    uint32_t rng;
} trace_t;

typedef struct {
    physics_desc_t desc;
    vec3_t position;
    vec3_t velocity;
} trace_body_t;

static const float TRACE_DT_S = 0.015625f; /* 1/64 keeps the tangent approach exact. */

/* A 32-bit linear congruential sequence with defined unsigned wrap. */
static uint32_t trace_next(trace_t *trace);

/* Samples a half-open interval from the high 24 bits. */
static float trace_float(trace_t *trace, float low, float high);

/* Mixes moving spheres and boxes, static obstacles, friction and speed limits. */
static trace_body_t trace_random(trace_t *trace, trace_layout_t layout, size_t index);

/* Puts approaching shapes in different slot ranges, one row per contact. */
static trace_body_t trace_tangent(trace_layout_t layout, size_t index, size_t count);

/* Force an initially disjoint pair into contact inside one solver pass. */
static trace_body_t trace_push(trace_layout_t layout, size_t index);

/* Adds a new root and its body without assuming that their slot indices match. */
static bool trace_add(trace_t *trace, trace_body_t body);

/* Starts one scene and optionally leaves a contiguous gap and isolated holes. */
static bool trace_populate(trace_t *trace, trace_layout_t layout, size_t count);

/* Rejects invalid states even if two solvers produce matching NaN payloads. */
static bool trace_finite(const physics_world_t *world);

/* Runs one repeatable experiment and prints a 16-digit hexadecimal hash for each tick. */
static bool trace_run(trace_t *trace, trace_layout_t layout, trace_ground_t ground,
                      uint32_t seed, size_t count, size_t ticks);

int main(void)
{
    /* Keep capacity-sized storage off the stack, including in large-world builds. */
    static trace_t trace;
    const uint32_t seeds[] = {0x13579bdfu, 0x2468ace1u, 0xc001d00du, 0x76abc029u};
    const size_t sizes[] = {15, 17, 31, 64};
    size_t capacity = PHYSICS_MAX_BODIES;
    if (capacity > SCENE_MAX_NODES)
        capacity = SCENE_MAX_NODES;
    if (capacity < TRACE_MIN) {
        fprintf(stderr, "Physics trace needs at least %d bodies and nodes\n", TRACE_MIN);
        return 1;
    }
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); i++) {
        for (int layout = 0; layout < TRACE_LAYOUTS; layout++) {
            size_t count = sizes[i] < capacity ? sizes[i] : capacity;
            if (layout >= TRACE_HOLES)
                count = TRACE_MIN;
            for (int ground = 0; ground < TRACE_GROUNDS; ground++) {
                if (!trace_run(&trace, (trace_layout_t)layout, (trace_ground_t)ground,
                               seeds[i], count, TRACE_TICKS)) {
                    fprintf(stderr, "Trace seed %08" PRIx32 " layout %d terrain %d\n",
                            seeds[i], layout, ground);
                    return 1;
                }
            }
        }
    }
    /* Touch the last available slot without paying quadratic reference cost every tick. */
    if (!trace_run(&trace, TRACE_SHUFFLED, TRACE_HILLS, seeds[0], capacity, TRACE_CAP_TICKS))
        return 1;
    return fflush(stdout) == 0 ? 0 : 1;
}

static uint32_t trace_next(trace_t *trace)
{
    const uint32_t multiplier = UINT32_C(1664525);
    const uint32_t increment = UINT32_C(1013904223);
    trace->rng = trace->rng * multiplier + increment;
    return trace->rng;
}

static float trace_float(trace_t *trace, float low, float high)
{
    const float unit = 0x1p-24f;
    float fraction = (float)(trace_next(trace) >> TRACE_SHIFT) * unit;
    return low + (high - low) * fraction;
}

static trace_body_t trace_random(trace_t *trace, trace_layout_t layout, size_t index)
{
    const float spacing = layout == TRACE_SPARSE ? 4.0f : 0.75f;
    const float middle = 3.5f;
    float x = ((float)(index / TRACE_ROWS) - middle) * spacing;
    float z = ((float)(index % TRACE_ROWS) - middle) * spacing;
    trace_body_t body = {0};
    body.position.x = x + trace_float(trace, -0.2f, 0.2f);
    body.position.y = trace_float(trace, -0.5f, 2);
    body.position.z = z + trace_float(trace, -0.2f, 0.2f);
    body.velocity.x = trace_float(trace, -8, 8);
    body.velocity.y = trace_float(trace, -3, 3);
    body.velocity.z = trace_float(trace, -8, 8);
    body.desc.shape = trace_float(trace, 0, 1) < 0.5f ? PHYSICS_SHAPE_AABB : PHYSICS_SHAPE_SPHERE;
    body.desc.radius_m = trace_float(trace, 0.1f, 0.95f);
    body.desc.half_m.x = trace_float(trace, 0.02f, 1);
    body.desc.half_m.y = trace_float(trace, 0.1f, 0.8f);
    body.desc.half_m.z = trace_float(trace, 0.02f, 1);
    body.desc.inverse_mass = index % 5 == 0 ? 0 : trace_float(trace, 0.1f, 3);
    body.desc.max_horizontal_mps = index % 3 == 0 ? 0.0f : 6.0f;
    body.desc.friction = trace_float(trace, 0, 1);
    body.desc.restitution = trace_float(trace, 0, 1);
    return body;
}

static trace_body_t trace_tangent(trace_layout_t layout, size_t index, size_t count)
{
    const size_t pairs = count / 2;
    const size_t row = index % pairs;
    const bool moving = index >= pairs;
    const float spacing = 4;
    /* At x=1.1, radius 1, the closest-point gap rounds to 1 while x-radius
     * is greater than the box edge 0.1. An unpadded bounds test misses the impulse. */
    const float box = 0.1f;
    float scale = 1;
    float origin = 0;
    if (layout == TRACE_SCALE) {
        scale = row < TRACE_ROWS ? 0.00001f : 1;
        origin = row < TRACE_ROWS ? 0 : -65536.0f;
    }
    trace_body_t body = {
        .desc = { .shape = moving ? PHYSICS_SHAPE_SPHERE : PHYSICS_SHAPE_AABB,
                  .half_m = {box * scale, 1, 1}, .radius_m = scale,
                  .inverse_mass = moving ? 1.0f : 0.0f, .restitution = 1 },
        .position = {origin, 3, spacing * (float)row}
    };
    if (moving) {
        float x = origin + (1 + box) * scale;
        /* Keep the first eight rows exactly tangent, then straddle the boundary. */
        if (row >= TRACE_ROWS && row % 3 == 1)
            x = nextafterf(x, INFINITY);
        if (row >= TRACE_ROWS && row % 3 == 2)
            x = nextafterf(x, -INFINITY);
        body.position.x = x + scale * TRACE_DT_S;
        body.velocity.x = -scale;
    }
    return body;
}

static trace_body_t trace_push(trace_layout_t layout, size_t index)
{
    /* A wall pushes the middle body right into a third body. Swap which
     * participant moves to exercise both sides of a sequential contact. */
    const float first[] = {0.1f, 0, 2.3f, 12};
    const float later[] = {0, 2.3f, 0.1f, 12};
    const float spacing = 4;
    size_t column = index / TRACE_ROWS;
    float x = layout == TRACE_PUSH_FIRST ? first[column] : later[column];
    float half = x == 0 ? 1.0f : 0.5f;
    return (trace_body_t){
        .desc = { .shape = PHYSICS_SHAPE_AABB, .half_m = {half, 1, 1},
                  .inverse_mass = x == 0 ? 0.0f : 1.0f },
        .position = {x, 3, spacing * (float)(index % TRACE_ROWS)}
    };
}

static bool trace_add(trace_t *trace, trace_body_t body)
{
    size_t slot = 0;
    return scene_add(&trace->scene, &body.desc.node, NN_NONE) == SCENE_OK &&
           scene_set_position(&trace->scene, body.desc.node, body.position) == SCENE_OK &&
           physics_add(&trace->world, &slot, body.desc) == PHYSICS_OK &&
           physics_set_velocity(&trace->world, slot, body.velocity) == PHYSICS_OK;
}

static bool trace_populate(trace_t *trace, trace_layout_t layout, size_t count)
{
    for (size_t i = 0; i < count; i++)
        trace->order[i] = i;
    if (layout == TRACE_SHUFFLED) {
        for (size_t end = count; end > 1; end--) {
            size_t choice = trace_next(trace) % end;
            size_t saved = trace->order[choice];
            trace->order[choice] = trace->order[end - 1];
            trace->order[end - 1] = saved;
        }
    }
    for (size_t i = 0; i < count; i++) {
        trace_body_t body;
        if (layout == TRACE_TANGENT || layout == TRACE_SCALE)
            body = trace_tangent(layout, i, count);
        else if (layout == TRACE_PUSH_FIRST || layout == TRACE_PUSH_LATER)
            body = trace_push(layout, i);
        else if (layout == TRACE_XY || layout == TRACE_YZ) {
            body = trace_random(trace, layout, trace->order[i]);
            /* Two narrow vertical walls with a wide static shelf at the bottom. */
            body.position.y = (float)(i % TRACE_ROWS) * 0.75f;
            if (layout == TRACE_XY)
                body.position.z = 0;
            else {
                body.position.z = body.position.x;
                body.position.x = 0;
            }
            if (i == 0) {
                body.desc.shape = PHYSICS_SHAPE_AABB;
                body.desc.half_m = vec_make(12, 0.2f, 12);
            }
        } else
            body = trace_random(trace, layout, trace->order[i]);
        if (!trace_add(trace, body))
            return false;
    }
    if (layout == TRACE_HOLES) {
        for (size_t i = 0; i < count; i++) {
            if (i / TRACE_ROWS != 1 && i % 5 != 1)
                continue;
            size_t node = trace->world.bodies[i].node.slot;
            if (physics_remove(&trace->world, i) != PHYSICS_OK ||
                scene_remove(&trace->scene, node) != SCENE_OK)
                return false;
        }
    }
    return true;
}

static bool trace_finite(const physics_world_t *world)
{
    for (size_t i = 0; i < world->count; i++) {
        const physics_body_t *body = &world->bodies[i];
        if (!body->occupied)
            continue;
        vec3_t p = world->scene->nodes[body->node.slot].position;
        vec3_t v = body->velocity_mps;
        if (!isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z) ||
            !isfinite(v.x) || !isfinite(v.y) || !isfinite(v.z))
            return false;
    }
    return true;
}

static bool trace_run(trace_t *trace, trace_layout_t layout, trace_ground_t ground,
                      uint32_t seed, size_t count, size_t ticks)
{
    trace->rng = seed;
    if (scene_init(&trace->scene) != SCENE_OK ||
        physics_init(&trace->world, &trace->scene) != PHYSICS_OK ||
        !trace_populate(trace, layout, count))
        return false;
    terrain_t terrain = { .height_m = trace->heights, .grid = TRACE_GRID, .cell_m = 1 };
    for (size_t i = 0; i < TRACE_GRID * TRACE_GRID; i++)
        trace->heights[i] = ground == TRACE_HILLS ? trace_float(trace, -1, 1) : 0;
    const terrain_t *floor_field = ground == TRACE_AIR ? NULL : &terrain;
    if (ground == TRACE_AIR)
        trace->world.gravity_mps2 = vec_zero();

    for (size_t tick = 0; tick < ticks; tick++) {
        if (layout == TRACE_HOLES && tick == TRACE_REFILL) {
            for (size_t i = 0; i < TRACE_ROWS; i++) {
                if (!trace_add(trace, trace_random(trace, layout, i)))
                    return false;
            }
        }
        /* Preserve the authored first contact, then vary each scene by seed. */
        if (tick % TRACE_KICK_PERIOD == 1) {
            for (size_t i = 0; i < trace->world.count; i++) {
                if (!trace->world.bodies[i].occupied)
                    continue;
                float x = trace_float(trace, -64, 64);
                float z = trace_float(trace, -64, 64);
                if (physics_set_accel(&trace->world, i, vec_make(x, 0, z)) != PHYSICS_OK)
                    return false;
            }
        }
        uint64_t hash = 0;
        if (physics_step(&trace->world, floor_field, TRACE_DT_S) != PHYSICS_OK ||
            replay_hash(&trace->world, &hash) != REPLAY_OK || !trace_finite(&trace->world) ||
            printf("%016" PRIx64 "\n", hash) < 0) {
            fprintf(stderr, "Physics trace tick %zu\n", tick);
            return false;
        }
    }
    return true;
}
