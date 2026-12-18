/* test_control_replay.c: compare the authoritative trace with isolated player steps. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/control_replay.h"
#include "nn3d/prediction.h"
#include "nn3d/replay.h"
#include "control_rig.h"
#include "test.h"

enum {
    CONTROL_TEST_REVERSE = 120,
    CONTROL_TEST_REPLAY_STEPS = CONTROL_TEST_REVERSE + CONTROL_TEST_REVERSE,
    CONTROL_TEST_REPLAY_JUMP = 80,
    CONTROL_TEST_YAW_PERIOD = 4
};

/* Tangent on the ground. A forward step drives the player between both spheres. */
static const vec3_t CONTROL_TEST_LEFT_M = {.x = -0.8f, .y = 0.5f, .z = -0.6f};
static const vec3_t CONTROL_TEST_RIGHT_M = {.x = 0.8f, .y = 0.5f, .z = -0.6f};
static const vec3_t CONTROL_TEST_DROP_M = {.y = 0.6f};
static const vec3_t CONTROL_TEST_FALL_MPS = {.y = -3};
static const vec3_t CONTROL_TEST_OFFSET_M = {.x = 0.5f};
static const float CONTROL_TEST_CORRECTION_HZ = 3;
static const vec3_t CONTROL_TEST_ROTATION_RAD = {.y = 1};
static const vec3_t CONTROL_TEST_SCALE = {.x = 2, .y = 3, .z = 4};

/* Keep both the rig and the replay scratch off the WebAssembly stack. */
typedef struct {
    control_rig_t rig;
    scene_t display;
    physics_world_t scratch;
} control_replay_fixture_t;

/* Add a stationary solid to the rig and return its slot. */
static bool test_control_fixed(control_rig_t *rig, size_t *slot, vec3_t position);

/* Place fixed peers on both sides of the player's slot and start a buffered fall. */
static bool test_control_drop(control_rig_t *rig);

/* Check the entire mutable tail, including future controller fields. */
static void test_control_saved_fields(control_rig_t *rig);

/* Advance one scripted command and return its gameplay hash. */
static uint64_t test_control_tick(control_rig_t *rig, physics_world_t *scratch, size_t tick);

/* Compare a full step trace to isolated replay from the same checkpoint. */
static void test_control_resimulate(control_rig_t *rig, physics_world_t *scratch);

/* Rewind a bounded pose and replay the same impact after replacing the live bound. */
static void test_control_bounds(control_rig_t *rig, physics_world_t *scratch);

/* Rendering a correction also respects a separate manual display matrix. */
static void test_control_draw(const control_rig_t *rig, scene_t *display);

/* A scratch-only contact must not become a live overlap when the solid turns into a trigger. */
static bool test_control_contact(control_rig_t *rig, physics_world_t *scratch,
                                 const control_state_t *saved);

/* Restore and replay while a trigger is about to hand an overlap to its peer. */
static void test_control_handoff(control_rig_t *rig, physics_world_t *scratch);

/* A recycled player slot rejects both replay and restoration of the old lifetime. */
static void test_control_stale(control_rig_t *rig, const control_state_t *saved,
                               physics_world_t *scratch);

void test_control_replay_run(void)
{
    control_replay_fixture_t *fixture = calloc(1, sizeof(*fixture));
    if (!test_check(fixture != NULL, "allocate replay fixture"))
        return;
    control_rig_t *rig = &fixture->rig;
    if (test_control_rig_init(rig)) {
        test_control_saved_fields(rig);
        test_control_resimulate(rig, &fixture->scratch);
        test_control_draw(rig, &fixture->display);
    }
    test_control_rig_deinit(rig);
    if (test_control_rig_init(rig))
        test_control_bounds(rig, &fixture->scratch);
    test_control_rig_deinit(rig);
    if (test_control_rig_init(rig))
        test_control_handoff(rig, &fixture->scratch);
    test_control_rig_deinit(rig);
    free(fixture);
}

static bool test_control_fixed(control_rig_t *rig, size_t *slot, vec3_t position)
{
    physics_desc_t peer = {.radius_m = CONTROL_TEST_RADIUS_M};
    return test_add_root(&rig->scene, &peer.node, position) &&
           physics_add(&rig->physics, slot, peer) == PHYSICS_OK;
}

static bool test_control_drop(control_rig_t *rig)
{
    size_t lower = NN_NONE;
    size_t higher = NN_NONE;
    if (physics_remove(&rig->physics, rig->body) != PHYSICS_OK ||
        !test_control_fixed(rig, &lower, CONTROL_TEST_LEFT_M) ||
        !test_control_add_player(rig) ||
        !test_control_fixed(rig, &higher, CONTROL_TEST_RIGHT_M) ||
        lower >= rig->body || higher <= rig->body)
        return false;
    if (scene_set_position(&rig->scene, rig->node, CONTROL_TEST_DROP_M) != SCENE_OK ||
        physics_set_velocity(&rig->physics, rig->body, CONTROL_TEST_FALL_MPS) != PHYSICS_OK)
        return false;
    control_t *control = &rig->control;
    control->cfg.tuning.max_speed_mps = 4;
    control->cfg.tuning.coyote_steps = 3;
    control->cfg.tuning.jump_buffer_steps = 4;
    control->cfg.tuning.fall_gravity = 2;
    input_script_press(&rig->input, CONTROL_TEST_JUMP, true);
    return control_latch(control) == CONTROL_OK;
}

static void test_control_saved_fields(control_rig_t *rig)
{
    _Static_assert(sizeof(control_state_t) <= PREDICTION_STATE_BYTES, "checkpoint fits");
    _Static_assert(offsetof(control_t, jump_latched) ==
                   offsetof(control_t, drive) + sizeof(control_drive_t), "mutable tail");
    control_t *control = &rig->control;
    control->jump_latched = true;
    control->coyote_left = 2;
    control->jump_buffer.remaining = 3;
    control->rising = true;
    control_state_t initial = {0};
    if (!test_check(control_save(control, &initial) == CONTROL_OK, "save controller"))
        return;
    unsigned char *fields = (unsigned char *)control + offsetof(control_t, jump_latched);
    control_state_t changed = {0};
    memset(fields, 1, sizeof(changed.runtime));
    if (!test_check(control_save(control, &changed) == CONTROL_OK, "capture changed fields"))
        return;
    memset(fields, 0, sizeof(changed.runtime));
    test_check(control_restore(control, &changed) == CONTROL_OK, "restore changed fields");
    bool complete = true;
    for (size_t i = 0; i < sizeof(changed.runtime); ++i)
        complete = complete && fields[i] == 1;
    test_check(complete, "every mutable controller byte survives local rollback");
    test_check(control_restore(control, &initial) == CONTROL_OK && control->jump_latched &&
               control->coyote_left == 2 && control->jump_buffer.remaining == 3 &&
               control->rising, "restore buffered jump, grace and rising state");
}

static uint64_t test_control_tick(control_rig_t *rig, physics_world_t *scratch, size_t tick)
{
    control_t *control = &rig->control;
    float forward = tick < CONTROL_TEST_REVERSE ? 1.0f : -1.0f;
    float look = tick % CONTROL_TEST_YAW_PERIOD ? 1.0f : 1.0f - (float)CONTROL_TEST_YAW_PERIOD;
    input_script_axis(&rig->input, CONTROL_TEST_FORWARD, forward);
    input_script_axis(&rig->input, CONTROL_TEST_LOOK_X, look);
    input_script_press(&rig->input, CONTROL_TEST_JUMP, tick == CONTROL_TEST_REPLAY_JUMP);
    test_check(control_look(control) == CONTROL_OK && control_latch(control) == CONTROL_OK,
               "fixed look and jump");
    scene_update(&rig->scene);
    test_check(control_drive(control, CONTROL_TEST_STEP_S) == CONTROL_OK, "apply command");
    physics_status_t status = PHYSICS_OK;
    if (scratch == NULL) {
        status = physics_step(&rig->physics, &rig->terrain, CONTROL_TEST_STEP_S);
    } else {
        physics_step_context_t context = {.scratch = scratch, .terrain = &rig->terrain};
        status = physics_step_single(&rig->physics, control->body, context, CONTROL_TEST_STEP_S);
    }
    test_check(status == PHYSICS_OK, "predicted player step");
    scene_update(&rig->scene);
    input_end_frame(&rig->input);
    uint64_t hash = 0;
    test_check(replay_hash(&rig->physics, &hash) == REPLAY_OK, "hash the predicted step");
    return hash;
}

static void test_control_resimulate(control_rig_t *rig, physics_world_t *scratch)
{
    if (!test_check(test_control_drop(rig), "fall between two fixed peers"))
        return;
    control_t *control = &rig->control;
    control_state_t saved = {0};
    if (!test_check(control_save(control, &saved) == CONTROL_OK, "checkpoint in flight"))
        return;
    uint64_t expected[CONTROL_TEST_REPLAY_STEPS] = {0};
    const physics_body_t *body = &rig->physics.bodies[rig->body];
    expected[0] = test_control_tick(rig, NULL, 0);
    test_check(body->velocity_mps.y < 0 && control->jump_buffer.remaining > 0,
               "buffer a press while falling");
    expected[1] = test_control_tick(rig, NULL, 1);
    test_check(body->landing_jump && body->velocity_mps.y == control->cfg.tuning.jump_mps,
               "launch the buffered jump on contact");
    for (size_t tick = 2; tick < CONTROL_TEST_REPLAY_STEPS; ++tick)
        expected[tick] = test_control_tick(rig, NULL, tick);
    physics_report_t report = {0};
    memcpy(&report, &rig->physics.report, sizeof(report));
    if (!test_check(control_restore(control, &saved) == CONTROL_OK, "restore airborne player"))
        return;
    test_check(test_near_vec(mat_translation(rig->scene.nodes[rig->node].world), saved.position),
               "restore refreshes the world pose before the next step");
    for (size_t tick = 0; tick < CONTROL_TEST_REPLAY_STEPS; ++tick) {
        if (!test_check(test_control_tick(rig, scratch, tick) == expected[tick],
                        "single-body re-step matches the full trace"))
            return;
    }
    test_check(!memcmp(&report, &rig->physics.report, sizeof(report)),
               "re-simulation never publishes new contacts");
}

static void test_control_bounds(control_rig_t *rig, physics_world_t *scratch)
{
    physics_bounds_t bounds = {.min_x = -1, .max_x = 1, .min_z = -1, .max_z = 1};
    physics_world_t *world = &rig->physics;
    control_state_t saved = {0};
    physics_frame_t frame = {0};
    physics_history_t history = {0};
    if (!test_check(physics_history_init(&history, &frame, 1) == PHYSICS_OK &&
                    physics_set_bounds(world, rig->body, &bounds) == PHYSICS_OK &&
                    physics_set_velocity(world, rig->body, vec_make(8, 0, 0)) == PHYSICS_OK &&
                    control_save(&rig->control, &saved) == CONTROL_OK, "checkpoint near edge"))
        return;
    if (!test_check(physics_step(world, &rig->terrain, 1) == PHYSICS_OK,
                    "reach the edge on the full step"))
        return;
    scene_update(&rig->scene);
    uint64_t expected = 0;
    if (!test_check(replay_hash(world, &expected) == REPLAY_OK &&
                    physics_history_record(&history, world, 1) == PHYSICS_OK &&
                    physics_set_bounds(world, rig->body, NULL) == PHYSICS_OK &&
                    control_restore(&rig->control, &saved) == CONTROL_OK,
                    "restore a checkpoint with bounds"))
        return;
    physics_ray_t ray = {
        .start = {2, 0.5f, 0}, .delta = {-2, 0, 0}, .ignore_node = NN_NONE
    };
    physics_rewind_t rewind = {.tick = 1, .ignore = NN_REF_NONE};
    physics_segment_hit_t hit = {0};
    test_check(physics_history_cast(&history, &hit, &rewind, ray) == PHYSICS_OK &&
               hit.body.generation == saved.ref.generation && test_near(hit.point.x, 1),
               "history retained the bounded collider");
    physics_step_context_t context = {.scratch = scratch, .terrain = &rig->terrain};
    test_check(physics_step_single(world, saved.ref, context, 1) == PHYSICS_OK,
               "replay the bounded step");
    scene_update(&rig->scene);
    uint64_t actual = 0;
    test_check(replay_hash(world, &actual) == REPLAY_OK && actual == expected,
               "replayed impact matches the full step");
}

static void test_control_draw(const control_rig_t *rig, scene_t *display)
{
    assert(rig && display && display != &rig->scene);
    scene_status_t status = scene_interpolate(&rig->scene, display, 1);
    if (!test_check(status == SCENE_OK, "display pose"))
        return;
    const control_t *control = &rig->control;
    size_t slot = rig->node;
    vec3_t position = display->nodes[slot].position;
    vec3_t before = vec_add(position, CONTROL_TEST_OFFSET_M);
    control_frame_t frame = {
        .position = position,
        .frequency_hz = CONTROL_TEST_CORRECTION_HZ,
        .dt_s = CONTROL_TEST_STEP_S
    };
    ease_spring_vec_t error = {0};
    test_check(control_correct(&error, before, position, 1) == CONTROL_OK &&
               control_present(control, display, &error, frame) == CONTROL_OK &&
               error.value.x > 0 && error.value.x < CONTROL_TEST_OFFSET_M.x,
               "smooth a small correction");
    vec3_t cached = display->nodes[slot].position;
    mat4_t local = mat_from_trs(position, CONTROL_TEST_ROTATION_RAD, CONTROL_TEST_SCALE);
    test_check(scene_set_local(display, slot, local) == SCENE_OK &&
               control_present(control, display, &error, frame) == CONTROL_OK,
               "display the next correction on a manual root");
    mat4_t drawn = display->nodes[slot].world;
    test_check(test_near_vec(mat_translation(drawn), vec_add(position, error.value)) &&
               test_near_vec(mat_right(drawn), mat_right(local)) &&
               test_near_vec(display->nodes[slot].position, cached) &&
               test_near_vec(rig->scene.nodes[slot].position, position),
               "move only the active display root without changing its basis");
    test_check(control_correct(&error, before, position, 0) == CONTROL_OK &&
               vec_near(error.value, vec_zero(), 0), "snap beyond the cap");
    frame.position.x = NAN;
    test_check(control_present(control, display, &error, frame) == CONTROL_ERR_ARG &&
               !memcmp(&drawn, &display->nodes[slot].world, sizeof(drawn)),
               "reject nonfinite display poses before writing");
}

static bool test_control_contact(control_rig_t *rig, physics_world_t *scratch,
                                 const control_state_t *saved)
{
    physics_world_t *world = &rig->physics;
    size_t solid = NN_NONE;
    vec3_t side = {.x = -CONTROL_TEST_RADIUS_M, .y = CONTROL_TEST_RADIUS_M};
    physics_step_context_t step = {.scratch = scratch};
    if (!test_control_fixed(rig, &solid, side) ||
        control_restore(&rig->control, saved) != CONTROL_OK ||
        physics_step_single(world, saved->ref, step, CONTROL_TEST_STEP_S) != PHYSICS_OK)
        return false;
    if (!test_check(rig->scene.nodes[rig->node].position.x > 0, "replay pushes off the solid"))
        return false;

    /* Move away before the next live step. This new trigger never owned an overlap. */
    world->bodies[solid].trigger = true;
    size_t node = world->bodies[solid].node.slot;
    vec3_t away = {.x = -5};
    return scene_set_position(&rig->scene, node, away) == SCENE_OK;
}

static void test_control_handoff(control_rig_t *rig, physics_world_t *scratch)
{
    physics_world_t *world = &rig->physics;
    world->gravity_mps2 = vec_zero();
    control_state_t saved = {0};
    size_t peer = NN_NONE;
    physics_desc_t sensor = {.radius_m = 1, .trigger = true};
    if (!test_check(control_save(&rig->control, &saved) == CONTROL_OK &&
                    test_add_root(&rig->scene, &sensor.node, vec_zero()) &&
                    physics_add(world, &peer, sensor) == PHYSICS_OK, "add a second trigger"))
        return;
    world->bodies[rig->body].trigger = true;
    if (!test_check(physics_step(world, NULL, CONTROL_TEST_STEP_S) == PHYSICS_OK &&
                    world->report.count == 1 &&
                    world->report.events[0].kind == PHYSICS_TRIGGER_BEGIN &&
                    world->report.events[0].a.slot == rig->body, "player owns the overlap"))
        return;
    world->bodies[rig->body].trigger = false;
    if (!test_check(test_control_contact(rig, scratch, &saved) && world->report.count == 1 &&
                    world->report.events[0].kind == PHYSICS_TRIGGER_BEGIN,
                    "replay preserves the pending trigger handoff"))
        return;
    vec3_t away = vec_make(5, 0, 0);
    test_check(scene_set_position(&rig->scene, sensor.node, away) == SCENE_OK &&
               physics_step(world, NULL, CONTROL_TEST_STEP_S) == PHYSICS_OK &&
               world->report.count == 1 && world->report.events[0].kind == PHYSICS_TRIGGER_END &&
               world->report.events[0].a.slot == peer, "remaining trigger reports one exit");
    test_control_stale(rig, &saved, scratch);
}

static void test_control_stale(control_rig_t *rig, const control_state_t *saved,
                               physics_world_t *scratch)
{
    assert(rig && saved && scratch);
    physics_desc_t desc = {.node = rig->node, .radius_m = CONTROL_TEST_RADIUS_M, .inverse_mass = 1};
    physics_world_t *world = &rig->physics;
    physics_status_t removed = physics_remove(world, rig->body);
    if (!test_check(removed == PHYSICS_OK, "remove the player"))
        return;
    physics_status_t added = physics_add(world, &rig->body, desc);
    if (!test_check(added == PHYSICS_OK && rig->body == saved->ref.slot, "recycle the player slot"))
        return;
    physics_step_context_t step = {.scratch = scratch};
    physics_status_t status = physics_step_single(world, saved->ref, step, CONTROL_TEST_STEP_S);
    test_check(status == PHYSICS_ERR_STALE, "replaying a recycled body fails");
    control_t *control = &rig->control;
    control_status_t bound = control_attach(control, rig->node, rig->body, CONTROL_DRIVE_PHYSICS);
    if (!test_check(bound == CONTROL_OK, "bind the replacement body"))
        return;
    test_check(control_restore(control, saved) == CONTROL_ERR_ARG,
               "a new lifetime cannot use the old checkpoint");

    /* The reference selects the destination. The copied body would overwrite its generation. */
    control_state_t mixed = *saved;
    mixed.body.generation = control->body.generation;
    test_check(control_restore(control, &mixed) == CONTROL_ERR_ARG,
               "a matching body cannot authorize a stale reference");
    mixed.ref = control->body;
    mixed.body.generation = saved->body.generation;
    test_check(control_restore(control, &mixed) == CONTROL_ERR_ARG,
               "a matching reference cannot restore a stale body");
}
