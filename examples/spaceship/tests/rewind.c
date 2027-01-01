/* Flight prediction with a delayed checkpoint and a server-side history query. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "nn3d/control_replay.h"
#include "rewind.h"

enum {
    SAVE_TICK = 40,
    DELAY_TICKS = 12,
    TURN_TICKS = DELAY_TICKS / 2,
    HISTORY_FRAMES = DELAY_TICKS + 1,
    STEP_HZ = 60
};

static const float STEP_S = 1.0f / (float)STEP_HZ;
static const float EPSILON_M = 0.0001f;
static const vec3_t DRIFT_M = {.x = 0.36f};

typedef struct {
    scene_t scene;
    scene_t display;
    input_t input;
    physics_world_t world;
    physics_world_t scratch;
    physics_history_t history;
    physics_frame_t frames[HISTORY_FRAMES];
    control_t control;
    spaceship_pilot_t pilot;
    const gate_course_t *gates;
} flight_rewind_t;

/* Bind a dynamic probe to a ship launched at the same pose as the flight example. */
static bool rewind_setup(flight_rewind_t *run);

/* Advance a full prediction step or replay the isolated body from a retained input. */
static bool flight_advance(flight_rewind_t *run, flight_command_t axes, bool replay);

/* Correct a drifting prediction and retain the corrected collider at each replay tick. */
static bool flight_reconcile(flight_rewind_t *run, const control_state_t *saved);
/* Compare the replayed pose, progress and presentation with uninterrupted flight. */
static bool rewind_matches(flight_rewind_t *run, const spaceship_pilot_t *expected,
                           vec3_t start, vec3_t drawn);

/* A correction must decay on the display graph without disturbing simulation. */
static bool flight_present(flight_rewind_t *run, vec3_t drawn);

/* The checkpoint intersects its original collider while the live ship has flown on. */
static bool flight_probe(const flight_rewind_t *run, const control_state_t *saved);

bool spaceship_test_rewind(const gate_course_t *gates, spaceship_pilot_t *result)
{
    if (!gates || !result)
        return false;
    flight_rewind_t *run = calloc(1, sizeof(*run));
    if (!run)
        return false;
    run->gates = gates;
    control_state_t saved = {0};
    bool passed = rewind_setup(run) && control_save(&run->control, &saved) == CONTROL_OK &&
                  physics_history_record(&run->history, &run->world, SAVE_TICK) == PHYSICS_OK;
    if (!passed) {
        fputs("Spaceship rewind failed to save the flight checkpoint.\n", stderr);
    } else if (!flight_reconcile(run, &saved)) {
        passed = false;
        fputs("Spaceship rewind failed to restore and replay the delayed commands.\n", stderr);
    } else if (!flight_probe(run, &saved)) {
        passed = false;
        fputs("Spaceship rewind expected a historical hit and a clear live ray.\n", stderr);
    } else {
        *result = run->pilot;
        printf("Spaceship rewind restored tick %d and replayed %d commands to tick %d.\n",
               SAVE_TICK, DELAY_TICKS, SAVE_TICK + DELAY_TICKS);
    }
    free(run);
    return passed;
}

static bool rewind_setup(flight_rewind_t *run)
{
    static const float radius_m = 0.5f;
    assert(run && run->gates);
    spaceship_pilot_reset(&run->pilot);
    size_t node = NN_NONE;
    if (scene_init(&run->scene) != SCENE_OK ||
        scene_add(&run->scene, &node, NN_NONE) != SCENE_OK ||
        scene_set_position(&run->scene, node, run->pilot.state.motion.position) != SCENE_OK ||
        input_init(&run->input, (input_map_t){0}) != INPUT_OK ||
        physics_init(&run->world, &run->scene) != PHYSICS_OK ||
        physics_history_init(&run->history, run->frames, HISTORY_FRAMES) != PHYSICS_OK)
        return false;
    run->world.gravity_mps2 = vec_zero();
    size_t body = NN_NONE;
    physics_desc_t hull = {.node = node, .radius_m = radius_m, .inverse_mass = 1};
    control_cfg_t cfg = {.scene = &run->scene, .physics = &run->world, .input = &run->input};
    if (physics_add(&run->world, &body, hull) != PHYSICS_OK ||
        control_init(&run->control, cfg) != CONTROL_OK ||
        control_attach(&run->control, node, body, CONTROL_DRIVE_PHYSICS) != CONTROL_OK)
        return false;
    for (size_t tick = 0; tick < SAVE_TICK; ++tick) {
        if (!flight_advance(run, (flight_command_t){.throttle = 1}, false))
            return false;
    }
    return true;
}

static bool flight_advance(flight_rewind_t *run, flight_command_t axes, bool replay)
{
    assert(run && run->gates);
    vec3_t start = run->pilot.state.motion.position;
    if (spaceship_replay(&run->pilot, axes, run->gates, STEP_S) != PILOT_OK)
        return false;
    vec3_t velocity = vec_scale(vec_sub(run->pilot.state.motion.position, start), STEP_HZ);
    if (scene_snapshot(&run->scene) != SCENE_OK ||
        physics_set_velocity(&run->world, run->control.body.slot, velocity) != PHYSICS_OK)
        return false;
    if (replay) {
        physics_step_context_t context = {.scratch = &run->scratch};
        if (physics_step_single(&run->world, run->control.body, context, STEP_S) != PHYSICS_OK)
            return false;
    } else if (physics_step(&run->world, NULL, STEP_S) != PHYSICS_OK) {
        return false;
    }
    scene_update(&run->scene);
    return true;
}

static bool flight_reconcile(flight_rewind_t *run, const control_state_t *saved)
{
    assert(run && saved);
    spaceship_pilot_t checkpoint = run->pilot;
    flight_command_t pending[DELAY_TICKS] = {0};
    size_t node = run->control.node.slot;
    /* Inject a local body error while the pilot commands continue on the correct route. */
    if (scene_set_position(&run->scene, node, vec_add(saved->position, DRIFT_M)) != SCENE_OK)
        return false;
    for (size_t i = 0; i < DELAY_TICKS; ++i) {
        pending[i].throttle = 1;
        pending[i].turn = i < TURN_TICKS ? -1 : 0;
        if (!flight_advance(run, pending[i], false))
            return false;
    }
    spaceship_pilot_t expected = run->pilot;
    vec3_t drawn = run->scene.nodes[node].position;
    /* Check the restored velocity before the next command replaces it. */
    vec3_t velocity = {0};
    if (control_restore(&run->control, saved) != CONTROL_OK ||
        physics_velocity(&run->world, &velocity, saved->ref.slot) != PHYSICS_OK ||
        !vec_near(velocity, saved->body.velocity_mps, 0))
        return false;
    run->pilot = checkpoint;
    for (size_t i = 0; i < DELAY_TICKS; ++i) {
        uint64_t tick = SAVE_TICK + i + 1;
        if (!flight_advance(run, pending[i], true) ||
            physics_history_record(&run->history, &run->world, tick) != PHYSICS_OK)
            return false;
    }
    return rewind_matches(run, &expected, checkpoint.state.motion.position, drawn);
}

static bool rewind_matches(flight_rewind_t *run, const spaceship_pilot_t *expected,
                           vec3_t start, vec3_t drawn)
{
    size_t node = run->control.node.slot;
    return run->history.count == HISTORY_FRAMES && run->history.tick == SAVE_TICK + DELAY_TICKS &&
           vec_near(run->scene.nodes[node].position, expected->state.motion.position, EPSILON_M) &&
           vec_near(run->pilot.state.motion.position, expected->state.motion.position, EPSILON_M) &&
           run->pilot.state.motion.position.x > start.x &&
           run->pilot.state.motion.yaw_rad == expected->state.motion.yaw_rad &&
           run->pilot.wide == expected->wide &&
           run->pilot.state.motion.pitch_rad == expected->state.motion.pitch_rad &&
           run->pilot.state.roll_rad == expected->state.roll_rad &&
           run->pilot.state.motion.speed_mps == expected->state.motion.speed_mps &&
           run->pilot.run.next == expected->run.next &&
           run->pilot.run.elapsed_s == expected->run.elapsed_s && flight_present(run, drawn);
}

static bool flight_present(flight_rewind_t *run, vec3_t drawn)
{
    static const float snap_m = 1;
    static const float frequency_hz = 0.8f;
    assert(run);
    size_t node = run->control.node.slot;
    vec3_t position = run->scene.nodes[node].position;
    ease_spring_vec_t error = {0};
    control_frame_t frame = {.position = position, .frequency_hz = frequency_hz, .dt_s = STEP_S};
    if (control_correct(&error, drawn, position, snap_m) != CONTROL_OK ||
        !vec_near(error.value, DRIFT_M, EPSILON_M) ||
        scene_interpolate(&run->scene, &run->display, 1) != SCENE_OK ||
        control_present(&run->control, &run->display, &error, frame) != CONTROL_OK)
        return false;
    vec3_t displayed = run->display.nodes[node].position;
    return displayed.x > position.x && displayed.x < drawn.x &&
           vec_near(displayed, vec_add(position, error.value), EPSILON_M) &&
           vec_near(run->scene.nodes[node].position, position, 0);
}

static bool flight_probe(const flight_rewind_t *run, const control_state_t *saved)
{
    static const vec3_t down = {.y = -2};
    assert(run && saved);
    physics_ray_t ray = {
        .start = vec_add(saved->position, vec_up()), .delta = down,
        .ignore_node = NN_NONE, .ignore_triggers = true
    };
    physics_rewind_t sample = {.tick = SAVE_TICK, .ignore = NN_REF_NONE};
    physics_segment_hit_t past = {0}, live = {0};
    return physics_history_cast(&run->history, &past, &sample, ray) == PHYSICS_OK &&
           sample.sampled == SAVE_TICK && past.body.slot == saved->ref.slot &&
           past.body.generation == saved->ref.generation &&
           physics_cast_segment_hit(&live, &run->world, ray) == PHYSICS_OK &&
           nn_ref_is_none(live.body) && live.fraction == 1;
}
