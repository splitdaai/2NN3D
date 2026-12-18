/* test_wheel.c: exercise a rectangular rig on synthetic heightfields. */

#include <math.h>

#include "nn3d/wheel.h"
#include "test.h"

enum { WHEEL_GRID = 5, WHEEL_RAISED = 6 };
static const vec3_t WHEEL_HUBS[] = {
    { -1, 0, -1 }, { 1, 0, -1 }, { -1, 0, 1 }, { 1, 0, 1 }
};

/* Construct an upright movement root and separate visual pivots. */
static bool wheel_setup(scene_t *scene, wheel_rig_t *rig);

/* On level ground, check lift, zero suspension travel and the interpolation midpoint. */
static void wheel_level(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain);

/* Forward and reverse use signed distance and independent front steering angles. */
static void wheel_turn(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain);

/* A fractional saddle sample must lie on the triangle used for physics contacts. */
static void wheel_saddle(scene_t *scene, const wheel_rig_t *rig, terrain_t *terrain);

/* Rotate the movement root to put the same slope across the axle. */
static void wheel_slope(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain);

/* Two in-line hubs determine pitch but supply no roll measurement. */
static void wheel_tandem(scene_t *scene, const wheel_rig_t *rig, terrain_t *terrain);

/* Raise just one wheel and test both tilt and travel limits. */
static void wheel_bump(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain);

/* Leave the ground and roll back onto the bump without blending from midair. */
static void wheel_rewind(scene_t *scene, const wheel_rig_t *rig, terrain_t *terrain);

/* A stale last wheel or bad configuration must leave earlier nodes alone. */
static void wheel_reject(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain);

void test_wheel_run(void)
{
    scene_t scene = {0};
    wheel_rig_t rig = {0};
    terrain_t terrain;
    if (!test_check(wheel_setup(&scene, &rig), "wheel rig setup"))
        return;
    if (!test_check(terrain_init_flat(&terrain, WHEEL_GRID, 1, 0) == TERRAIN_OK,
                    "wheel flat terrain"))
        return;
    wheel_level(&scene, &rig, &terrain);
    wheel_turn(&scene, &rig, &terrain);
    wheel_saddle(&scene, &rig, &terrain);
    wheel_slope(&scene, &rig, &terrain);
    wheel_tandem(&scene, &rig, &terrain);
    wheel_bump(&scene, &rig, &terrain);
    wheel_rewind(&scene, &rig, &terrain);
    wheel_reject(&scene, &rig, &terrain);
    terrain_deinit(&terrain);
}

static bool wheel_setup(scene_t *scene, wheel_rig_t *rig)
{
    size_t anchor, body;
    if (!test_add_root(scene, &anchor, vec_up()) ||
        scene_add(scene, &body, anchor) != SCENE_OK ||
        scene_capture_ref(scene, &rig->anchor, anchor) != SCENE_OK ||
        scene_capture_ref(scene, &rig->body, body) != SCENE_OK)
        return false;
    rig->count = sizeof(WHEEL_HUBS) / sizeof(WHEEL_HUBS[0]);
    rig->wheelbase_m = 2;
    rig->pitch_limit_rad = 1;
    rig->roll_limit_rad = 1;
    for (size_t i = 0; i < rig->count; ++i) {
        size_t slot;
        rig->wheels[i] = (wheel_cfg_t){
            .hub_m = WHEEL_HUBS[i], .radius_m = 0.5f, .travel_m = 0.125f,
            .steers = WHEEL_HUBS[i].z < 0
        };
        if (scene_add(scene, &slot, body) != SCENE_OK ||
            scene_capture_ref(scene, &rig->wheels[i].node, slot) != SCENE_OK)
            return false;
    }
    return true;
}

static void wheel_level(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain)
{
    scene_t view = {0};
    size_t body = rig->body.slot;
    test_check(scene_snapshot(scene) == SCENE_OK, "wheel snapshot");
    test_check(wheel_rig_step(scene, terrain, rig, (wheel_motion_t){0}) == WHEEL_OK,
               "wheel level step");
    test_check(test_near_vec(scene->nodes[rig->anchor.slot].position, vec_up()),
               "wheel root unchanged");
    test_check(test_near(scene->nodes[body].position.y, -0.5f) &&
               test_near_vec(quat_euler(scene->nodes[body].rotation), vec_zero()),
               "wheel level lift without tilt");
    for (size_t i = 0; i < rig->count; ++i) {
        const scene_node_t *wheel = &scene->nodes[rig->wheels[i].node.slot];
        test_check(test_near_vec(wheel->position, WHEEL_HUBS[i]), "wheel level no travel");
    }
    test_check(scene_interpolate(scene, &view, 0.5f) == SCENE_OK &&
               test_near(view.nodes[body].position.y, -0.25f) &&
               test_near(view.nodes[rig->wheels[0].node.slot].position.x, -0.5f),
               "wheel interpolation preserves fixed-step endpoints");
}

static void wheel_turn(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain)
{
    const scene_node_t *left = &scene->nodes[rig->wheels[0].node.slot];
    const scene_node_t *right = &scene->nodes[rig->wheels[1].node.slot];
    const scene_node_t *rear = &scene->nodes[rig->wheels[2].node.slot];
    wheel_motion_t drive = { .steer_rad = atanf(0.5f), .distance_m = 0.5f };
    float inner = atanf(2.0f / 3.0f);
    float outer = atanf(2.0f / 5.0f);
    test_check(wheel_rig_step(scene, terrain, rig, drive) == WHEEL_OK, "wheel left turn");
    test_check(test_near_vec(quat_euler(left->rotation), vec_make(-1, inner, 0)) &&
               test_near_vec(quat_euler(right->rotation), vec_make(-1, outer, 0)),
               "wheel Ackermann steering and spin");
    test_check(test_near_vec(quat_euler(rear->rotation), vec_make(-1, 0, 0)),
               "wheel fixed axle spins without steering");
    drive.steer_rad = -drive.steer_rad;
    drive.distance_m = -drive.distance_m;
    test_check(wheel_rig_step(scene, terrain, rig, drive) == WHEEL_OK &&
               test_near_vec(quat_euler(left->rotation), vec_make(1, -outer, 0)) &&
               test_near_vec(quat_euler(right->rotation), vec_make(1, -inner, 0)),
               "wheel reverse and right turn");
    test_check(wheel_rig_step(scene, terrain, rig, (wheel_motion_t){0}) == WHEEL_OK &&
               test_near_vec(quat_euler(left->rotation), vec_zero()), "wheel replay reset");
}

static void wheel_saddle(scene_t *scene, const wheel_rig_t *rig, terrain_t *terrain)
{
    wheel_rig_t single = *rig;
    single.count = 1;
    single.wheels[0].hub_m = vec_make(-0.25f, 0, -0.5f);
    terrain->height_m[WHEEL_RAISED] = 1;
    terrain->height_m[WHEEL_RAISED + WHEEL_GRID + 1] = 1;
    /* At (0.75, 0.5) within the cell the triangle is 0.75 m high, bilinear 0.5 m. */
    test_check(wheel_rig_step(scene, terrain, &single, (wheel_motion_t){0}) == WHEEL_OK &&
               test_near(scene->nodes[rig->body.slot].position.y, 0.25f),
               "wheel fractional contact agrees with physics");
}

static void wheel_slope(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain)
{
    const scene_node_t *body = &scene->nodes[rig->body.slot];
    size_t anchor = rig->anchor.slot;
    for (size_t i = 0; i < WHEEL_GRID * WHEEL_GRID; ++i)
        terrain->height_m[i] = 1 - 0.5f * (float)(i / WHEEL_GRID);
    float angle = atanf(0.5f);
    test_check(wheel_rig_step(scene, terrain, rig, (wheel_motion_t){0}) == WHEEL_OK &&
               test_near_vec(quat_euler(body->rotation), vec_make(angle, 0, 0)),
               "wheel uphill pitch");
    for (size_t i = 0; i < rig->count; ++i)
        test_check(test_near(scene->nodes[rig->wheels[i].node.slot].position.y, 0),
                   "wheel planar ground needs no travel");
    test_check(scene_set_euler(scene, anchor, vec_make(0, MAT_PI * 0.5f, 0)) == SCENE_OK &&
               wheel_rig_step(scene, terrain, rig, (wheel_motion_t){0}) == WHEEL_OK &&
               test_near_vec(quat_euler(body->rotation), vec_make(0, 0, angle)),
               "wheel yaw turns pitch into roll");
    test_check(scene_set_euler(scene, anchor, vec_zero()) == SCENE_OK, "wheel reset yaw");
}

static void wheel_tandem(scene_t *scene, const wheel_rig_t *rig, terrain_t *terrain)
{
    wheel_rig_t pair = *rig;
    pair.count = 2;
    pair.wheels[0].hub_m = vec_make(0, 0, -1);
    pair.wheels[1].hub_m = vec_make(0, 0, 1);
    pair.wheels[0].radius_m = 1;
    pair.wheels[1].radius_m = 1;
    wheel_motion_t motion = { .distance_m = 0.5f };
    const scene_node_t *body = &scene->nodes[pair.body.slot];
    const scene_node_t *front = &scene->nodes[pair.wheels[0].node.slot];
    test_check(wheel_rig_step(scene, terrain, &pair, motion) == WHEEL_OK &&
               test_near_vec(quat_euler(body->rotation), vec_make(atanf(0.5f), 0, 0)) &&
               test_near_vec(body->position, vec_zero()), "wheel in-line supports");
    test_check(test_near(quat_euler(front->rotation).x, -0.5f), "wheel spin uses radius");
}

static void wheel_bump(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain)
{
    const scene_node_t *body = &scene->nodes[rig->body.slot];
    for (size_t i = 0; i < WHEEL_GRID * WHEEL_GRID; ++i)
        terrain->height_m[i] = 0;
    terrain->height_m[WHEEL_RAISED] = 1;
    rig->pitch_limit_rad = 0.1f;
    rig->roll_limit_rad = 0.05f;
    test_check(wheel_rig_step(scene, terrain, rig, (wheel_motion_t){0}) == WHEEL_OK &&
               test_near_vec(quat_euler(body->rotation), vec_make(0.1f, 0, -0.05f)),
               "wheel corner lift limits pitch and roll");
    test_check(test_near(scene->nodes[rig->wheels[0].node.slot].position.y, 0.125f) &&
               test_near(scene->nodes[rig->wheels[1].node.slot].position.y, -0.125f),
               "wheel suspension limits compression and extension");
    for (size_t i = 0; i < rig->count; ++i) {
        const wheel_cfg_t *wheel = &rig->wheels[i];
        float travel = scene->nodes[wheel->node.slot].position.y - wheel->hub_m.y;
        test_check(fabsf(travel) <= wheel->travel_m, "wheel stays inside suspension limits");
    }
}

static void wheel_rewind(scene_t *scene, const wheel_rig_t *rig, terrain_t *terrain)
{
    scene_t view = {0};
    size_t root = rig->anchor.slot;
    size_t body = rig->body.slot;
    size_t wheel = rig->wheels[0].node.slot;
    vec3_t position = scene->nodes[body].position;
    vec3_t tilt = quat_euler(scene->nodes[body].rotation);
    vec3_t hub = scene->nodes[wheel].position;
    wheel_motion_t flight = { .distance_m = 0.5f, .airborne = true };
    test_check(scene_set_position(scene, root, vec_make(0, 5, 0)) == SCENE_OK &&
               wheel_rig_step(scene, terrain, rig, flight) == WHEEL_OK &&
               test_near_vec(scene->nodes[body].position, vec_zero()) &&
               test_near_vec(quat_euler(scene->nodes[body].rotation), vec_zero()),
               "wheel airborne chassis follows anchor instead of terrain");
    test_check(test_near_vec(scene->nodes[wheel].position, WHEEL_HUBS[0]) &&
               test_near(quat_euler(scene->nodes[wheel].rotation).x, -1),
               "wheel airborne hub has neutral travel and still spins");
    test_check(scene_snapshot(scene) == SCENE_OK &&
               scene_set_position(scene, root, vec_up()) == SCENE_OK &&
               wheel_rig_reset(scene, terrain, rig, (wheel_motion_t){0}) == WHEEL_OK &&
               scene_interpolate(scene, &view, 0.5f) == SCENE_OK, "wheel rollback refit");
    test_check(test_near_vec(view.nodes[body].position, position) &&
               test_near_vec(quat_euler(view.nodes[body].rotation), tilt) &&
               test_near_vec(view.nodes[wheel].position, hub) &&
               test_near_vec(quat_euler(view.nodes[wheel].rotation), vec_zero()),
               "wheel reset replaces body and wheel interpolation endpoints");
    test_check(test_near(view.nodes[root].position.y, 3), "wheel reset leaves anchor history");
}

static void wheel_reject(scene_t *scene, wheel_rig_t *rig, terrain_t *terrain)
{
    wheel_motion_t motion = { .distance_m = 0.5f };
    const scene_node_t *body = &scene->nodes[rig->body.slot];
    vec3_t position = body->position;
    terrain->height_m[WHEEL_RAISED] = 0;
    rig->wheels[0].radius_m = 0;
    test_check(wheel_rig_step(scene, terrain, rig, motion) == WHEEL_ERR_ARG,
               "wheel invalid radius");
    rig->wheels[0].radius_m = 0.5f;
    nn_ref_t stale = rig->wheels[3].node;
    size_t replacement;
    test_check(scene_remove(scene, stale.slot) == SCENE_OK &&
               scene_add(scene, &replacement, rig->body.slot) == SCENE_OK &&
               replacement == stale.slot, "wheel replacement");
    test_check(wheel_rig_step(scene, terrain, rig, motion) == WHEEL_ERR_SCENE &&
               test_near_vec(body->position, position) &&
               test_near_vec(quat_euler(scene->nodes[rig->wheels[0].node.slot].rotation),
                             vec_zero()), "wheel stale last reference prevents partial writes");
    rig->count = WHEEL_MAX_COUNT + 1;
    test_check(wheel_rig_step(scene, terrain, rig, motion) == WHEEL_ERR_ARG,
               "wheel count over capacity");
}
