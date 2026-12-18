/* landing.c exercises the grounded hull on a test apron and cargo lane. */

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "nn3d/control.h"
#include "landing.h"

enum { LANDING_GRID = 7, LANDING_SILL_TICKS = 42, LANDING_RAMP_TICKS = 100,
       LANDING_CARGO_TICKS = 48 };

static const float LANDING_STEP_S = 1.0f / 60.0f;
static const float LANDING_SPEED_MPS = 3.0f;
static const float LANDING_TOLERANCE_M = 0.01f;
static const float LANDING_RAMP_START_M = 2.0f;
static const float LANDING_RAMP_REACH_M = 0.25f;
static const float LANDING_RAMP_STOP_MPS = 0.25f;
static const float LANDING_CARGO_TRAVEL_M = 0.2f;

#define LANDING_HULL_RADIUS_M 0.5f
static const float LANDING_SILL_HEIGHT_M = 0.2f;
static const vec3_t LANDING_HULL_START = { -4, LANDING_HULL_RADIUS_M, 0 };
static const vec3_t LANDING_CARGO_START = { -2, 0.4f, 2 };

typedef struct {
    size_t node;
    size_t body;
} landing_actor_t;

typedef struct {
    scene_t scene;
    physics_world_t world;
    input_t input;
    control_t control;
    landing_actor_t hull;
    landing_actor_t cargo;
} landing_fixture_t;

/* Builds the apron colliders and attaches a scripted taxi controller. */
static bool landing_setup(landing_fixture_t *fixture);

/* Taxis over the sill and verifies the hull stops at the ramp. */
static bool landing_pad(landing_fixture_t *fixture, const terrain_t *terrain);

/* Taxis along the parallel cargo lane and checks for cargo displacement. */
static bool landing_cargo(landing_fixture_t *fixture, const terrain_t *terrain);

/* Adds a root collider at its initial position. */
static bool landing_add(physics_world_t *world, landing_actor_t *actor,
                        vec3_t position, physics_desc_t desc);

/* Drives the grounded hull toward +X and records its final position. */
static bool landing_taxi(landing_fixture_t *fixture, const terrain_t *terrain,
                         size_t ticks, vec3_t *position);

bool spaceship_test_landing(void)
{
    /* Flat apron through X=2, then a 2:1 ramp at the pad's edge. */
    float heights[LANDING_GRID * LANDING_GRID] = {
        0, 0, 0, 0, 0, 4, 8,
        0, 0, 0, 0, 0, 4, 8,
        0, 0, 0, 0, 0, 4, 8,
        0, 0, 0, 0, 0, 4, 8,
        0, 0, 0, 0, 0, 4, 8,
        0, 0, 0, 0, 0, 4, 8,
        0, 0, 0, 0, 0, 4, 8
    };
    const terrain_t terrain = { .height_m = heights, .grid = LANDING_GRID, .cell_m = 2.0f };
    landing_fixture_t fixture;
    return landing_setup(&fixture) && landing_pad(&fixture, &terrain) &&
           landing_cargo(&fixture, &terrain);
}

static bool landing_setup(landing_fixture_t *fixture)
{
    assert(fixture);
    const vec3_t sill_centre = { -2, LANDING_SILL_HEIGHT_M * 0.5f, 0 };
    const control_cfg_t steering = {
        .scene = &fixture->scene, .physics = &fixture->world, .input = &fixture->input,
        .actions = { .strafe = 1 },
        .tuning = {
            .accel_mps2 = 24.0f, .max_speed_mps = LANDING_SPEED_MPS, .air_accel_mps2 = 5.0f,
            .slope_limit_rad = 0.8f, .snap_m = 0.15f, .step_height_m = 0.25f
        }
    };
    if (scene_init(&fixture->scene) != SCENE_OK ||
        physics_init(&fixture->world, &fixture->scene) != PHYSICS_OK ||
        !landing_add(&fixture->world, &fixture->hull, LANDING_HULL_START, (physics_desc_t){
            .shape = PHYSICS_SHAPE_SPHERE, .radius_m = LANDING_HULL_RADIUS_M, .inverse_mass = 1
        }) ||
        !landing_add(&fixture->world, NULL, sill_centre, (physics_desc_t){
            .shape = PHYSICS_SHAPE_AABB, .half_m = { 0.5f, sill_centre.y, 0.5f }
        }) ||
        !landing_add(&fixture->world, &fixture->cargo, LANDING_CARGO_START, (physics_desc_t){
            .shape = PHYSICS_SHAPE_AABB, .half_m = { 0.4f, LANDING_CARGO_START.y, 0.4f },
            .inverse_mass = 1
        }) ||
        input_init(&fixture->input, (input_map_t){0}) != INPUT_OK ||
        control_init(&fixture->control, steering) != CONTROL_OK ||
        control_attach(&fixture->control, fixture->hull.node, fixture->hull.body,
                       CONTROL_DRIVE_PHYSICS) != CONTROL_OK) {
        fprintf(stderr, "landing pad fixture could not be built\n");
        return false;
    }
    input_script_enable(&fixture->input, true);
    input_script_axis(&fixture->input, steering.actions.strafe, 1);
    return true;
}

static bool landing_pad(landing_fixture_t *fixture, const terrain_t *terrain)
{
    assert(fixture && terrain);
    vec3_t position = vec_zero();
    bool grounded = false;
    if (!landing_taxi(fixture, terrain, LANDING_SILL_TICKS, &position) ||
        physics_grounded(&fixture->world, &grounded, fixture->hull.body) != PHYSICS_OK ||
        !grounded ||
        fabsf(position.y - LANDING_HULL_START.y - LANDING_SILL_HEIGHT_M) > LANDING_TOLERANCE_M) {
        fprintf(stderr, "landing hull did not climb the low sill (Y %.3f m)\n",
                (double)position.y);
        return false;
    }

    vec3_t velocity = vec_zero();
    if (!landing_taxi(fixture, terrain, LANDING_RAMP_TICKS, &position) ||
        physics_velocity(&fixture->world, &velocity, fixture->hull.body) != PHYSICS_OK ||
        fabsf(velocity.x) > LANDING_RAMP_STOP_MPS ||
        fabsf(velocity.y) > LANDING_RAMP_STOP_MPS ||
        fabsf(position.x - LANDING_RAMP_START_M) >= LANDING_RAMP_REACH_M) {
        fprintf(stderr, "landing hull did not stop at the steep ramp "
                        "(X %.3f m, velocity %.3f %.3f m/s)\n",
                (double)position.x, (double)velocity.x, (double)velocity.y);
        return false;
    }

    return true;
}

static bool landing_cargo(landing_fixture_t *fixture, const terrain_t *terrain)
{
    assert(fixture && terrain);
    const vec3_t start = { LANDING_HULL_START.x, LANDING_HULL_START.y, LANDING_CARGO_START.z };
    vec3_t position = vec_zero();
    vec3_t cargo_end = vec_zero();
    if (scene_set_position(&fixture->scene, fixture->hull.node, start) != SCENE_OK ||
        physics_set_velocity(&fixture->world, fixture->hull.body, vec_zero()) != PHYSICS_OK ||
        control_attach(&fixture->control, fixture->hull.node, fixture->hull.body,
                       CONTROL_DRIVE_PHYSICS) != CONTROL_OK ||
        !landing_taxi(fixture, terrain, LANDING_CARGO_TICKS, &position) ||
        scene_position(&fixture->scene, &cargo_end, fixture->cargo.node) != SCENE_OK ||
        cargo_end.x - LANDING_CARGO_START.x <= LANDING_CARGO_TRAVEL_M) {
        fprintf(stderr, "landing hull did not push loose cargo along the apron\n");
        return false;
    }
    return true;
}

static bool landing_add(physics_world_t *world, landing_actor_t *actor,
                        vec3_t position, physics_desc_t desc)
{
    assert(world && world->scene);
    size_t placed = NN_NONE;
    size_t collider = NN_NONE;
    if (scene_add(world->scene, &placed, NN_NONE) != SCENE_OK ||
        scene_set_position(world->scene, placed, position) != SCENE_OK)
        return false;
    desc.node = placed;
    if (physics_add(world, &collider, desc) != PHYSICS_OK)
        return false;
    if (actor)
        *actor = (landing_actor_t){.node = placed, .body = collider};
    return true;
}

static bool landing_taxi(landing_fixture_t *fixture, const terrain_t *terrain,
                         size_t ticks, vec3_t *position)
{
    assert(fixture && terrain && position);
    for (size_t tick = 0; tick < ticks; ++tick) {
        scene_update(&fixture->scene);
        if (control_drive(&fixture->control, LANDING_STEP_S) != CONTROL_OK ||
            physics_step(&fixture->world, terrain, LANDING_STEP_S) != PHYSICS_OK)
            return false;
    }
    return scene_position(&fixture->scene, position, fixture->hull.node) == SCENE_OK;
}
