/* Drops spheres and boxes on seeded heightfields and checks each completed solver step. */

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "nn3d/physics.h"
#include "property.h"

enum { PROPERTY_GRID = 9, PROPERTY_DROPS = 32, PROPERTY_TICKS = 180 };
static const float PROPERTY_DT_S = 1.0f / 60.0f;
static const float PROPERTY_SLOP_M = 0.01f; /* Physics contact tolerance. */
static const float PROPERTY_SPEED_EPS_MPS = 0.00001f;

typedef struct {
    scene_t scene;
    physics_world_t world;
    float heights[PROPERTY_GRID * PROPERTY_GRID];
    terrain_t terrain;
    size_t body;
    size_t node;
    float bottom_offset_m;
} property_drop_t;

typedef struct {
    size_t airborne;
    size_t landings;
    size_t capped;
    size_t spheres;
    size_t boxes;
} property_contacts_t;

/* Generates a fresh landscape and a falling body with a nonzero horizontal speed cap. */
static bool property_start_drop(property_drop_t *drop, property_rng_t *rng);

/* Tests finite poses and velocities, bottom clearance, and the horizontal cap on every tick. */
static bool property_drop_tick(property_drop_t *drop, property_contacts_t *counts);

bool property_physics(uint32_t seed)
{
    static property_drop_t drop;
    property_rng_t rng = { .state = seed };
    property_contacts_t counts = {0};
    for (size_t trial = 0; trial < PROPERTY_DROPS; trial++) {
        if (!property_start_drop(&drop, &rng))
            return false;
        if (drop.world.bodies[drop.body].shape == PHYSICS_SHAPE_SPHERE)
            counts.spheres++;
        else
            counts.boxes++;
        for (size_t tick = 0; tick < PROPERTY_TICKS; tick++) {
            if (!property_drop_tick(&drop, &counts)) {
                fprintf(stderr, "Physics drop %zu tick %zu\n", trial, tick);
                return false;
            }
        }
    }
    printf("Physics airborne %zu, landings %zu, at speed cap %zu, spheres %zu, boxes %zu\n",
           counts.airborne, counts.landings, counts.capped, counts.spheres, counts.boxes);
    return counts.airborne && counts.landings && counts.capped && counts.spheres && counts.boxes;
}

static bool property_start_drop(property_drop_t *drop, property_rng_t *rng)
{
    assert(drop != NULL && rng != NULL);
    drop->terrain = (terrain_t){ .height_m = drop->heights, .grid = PROPERTY_GRID, .cell_m = 4 };
    for (size_t i = 0; i < PROPERTY_GRID * PROPERTY_GRID; i++)
        drop->heights[i] = property_float(rng, -0.75f, 0.75f);
    float x = property_float(rng, -3, 3);
    float y = property_float(rng, 2, 6);
    float z = property_float(rng, -3, 3);
    if (scene_init(&drop->scene) != SCENE_OK ||
        physics_init(&drop->world, &drop->scene) != PHYSICS_OK ||
        scene_add(&drop->scene, &drop->node, NN_NONE) != SCENE_OK ||
        scene_set_position(&drop->scene, drop->node, vec_make(x, y, z)) != SCENE_OK)
        return false;
    float extent = property_float(rng, 0.15f, 0.7f);
    drop->bottom_offset_m = extent;
    physics_shape_t shape = (property_next(rng) & 1u) ? PHYSICS_SHAPE_SPHERE : PHYSICS_SHAPE_AABB;
    float cap = property_float(rng, 1, 4);
    physics_desc_t desc = { .node = drop->node, .shape = shape, .radius_m = extent,
                            .half_m = { extent, extent, extent }, .inverse_mass = 1,
                            .max_horizontal_mps = cap };
    float side = property_float(rng, -cap, cap);
    return physics_add(&drop->world, &drop->body, desc) == PHYSICS_OK &&
           physics_set_velocity(&drop->world, drop->body, vec_make(cap + 1, 0, side)) == PHYSICS_OK;
}

static bool property_drop_tick(property_drop_t *drop, property_contacts_t *counts)
{
    assert(drop != NULL && counts != NULL);
    const physics_body_t *body = &drop->world.bodies[drop->body];
    bool was_grounded = body->on_ground;
    if (physics_step(&drop->world, &drop->terrain, PROPERTY_DT_S) != PHYSICS_OK)
        return false;
    vec3_t p = drop->scene.nodes[drop->node].position;
    vec3_t v = body->velocity_mps;
    if (!isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z) ||
        !isfinite(v.x) || !isfinite(v.y) || !isfinite(v.z))
        return false;
    float ground = 0;
    if (terrain_surface_height(&drop->terrain, &ground, p.x, p.z) != TERRAIN_OK)
        return false;
    float clearance = p.y - drop->bottom_offset_m - ground;
    float speed = vec_length(vec_make(v.x, 0, v.z));
    if (clearance < -PROPERTY_SLOP_M || speed > body->max_horizontal_mps + PROPERTY_SPEED_EPS_MPS) {
        fprintf(stderr, "Clearance %g m, horizontal speed %g m/s, cap %g m/s\n",
                (double)clearance, (double)speed, (double)body->max_horizontal_mps);
        return false;
    }
    counts->airborne += !body->on_ground;
    counts->landings += !was_grounded && body->on_ground;
    counts->capped += fabsf(speed - body->max_horizontal_mps) <= PROPERTY_SPEED_EPS_MPS;
    return true;
}
