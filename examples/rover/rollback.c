/* rollback.c: one scripted prediction error on a quiet stretch of the course. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "nn3d/control_replay.h"
#include "rollback.h"

enum {
    ROLLBACK_SAVE = 40,
    ROLLBACK_DELAY = 12,
    ROLLBACK_ACK = ROLLBACK_SAVE + ROLLBACK_DELAY,
    ROLLBACK_REPEAT = ROLLBACK_ACK + 3 * ROVER_SIM_HZ,
    ROLLBACK_FRAMES = ROLLBACK_DELAY + 1,
    ROLLBACK_BYTES = 48
};

static const float ROLLBACK_LINE_PX = 16;
static const float ROLLBACK_STEER = 0.5f;
static const float ROLLBACK_TAIL_INSET_M = 0.4f;
static const float ROLLBACK_TRAVEL_TOLERANCE_M = 0.0001f;
static const float ROLLBACK_DRIFT_M = 0.36f / (float)ROLLBACK_DELAY;
static const float ROLLBACK_FREQUENCY_HZ = 0.8f;
static const float ROLLBACK_SNAP_M = 1;
static const float ROLLBACK_CM_PER_M = 100;
static const vec3_t ROLLBACK_ABOVE_M = {.y = 1};
static const vec3_t ROLLBACK_DOWN_M = {.y = -2};

typedef struct {
    renderer_t *renderer;
    hud_view_t view;
    hud_text_style_t line;
} rollback_panel_t;

/* Wheel travel accounts for terrain and contacts, separately from the drive command. */
typedef struct {
    control_state_t player;
    wheel_motion_t wheels;
} rollback_checkpoint_t;

struct rollback {
    rover_t *rover;
    scene_t scene;
    physics_world_t world;
    physics_world_t scratch;
    input_t input;
    control_t player;
    wheel_motion_t wheels;
    wheel_motion_t predicted;
    rollback_checkpoint_t start;
    rollback_checkpoint_t saved;
    physics_history_t history;
    physics_frame_t frames[ROLLBACK_FRAMES];
    ease_spring_vec_t error;
    float correction_m;
    size_t tick;
    size_t replayed;
    uint64_t sampled;
    bool presented;
    bool past_hit;
    bool live_hit;
};

/* Save the borrowed run's truck state in out. Report an invalid controller binding. */
static rover_status_t rollback_save(const rollback_t *run, rollback_checkpoint_t *out);

/* Check that the turn survives correction on the supplied course. Borrows the run. */
static bool rollback_is_corrected(const rollback_t *run);

/* Rewind the player to spawn. The other course objects never advance. */
static rover_status_t rollback_start(rollback_t *run);

/* Restore a borrowed checkpoint. Fail on a stale controller or rig binding. */
static rover_status_t rollback_restore(rollback_t *run, const rollback_checkpoint_t *checkpoint);

/* Advance the script once, then pause at the corrected pose for the readout. */
static rover_status_t rollback_step(rollback_t *run);

/* Drive the borrowed truck for one scripted tick. Report simulation or rig errors. */
static rover_status_t rollback_drive(rollback_t *run, size_t tick);

/* Replace the speculative path with the checkpoint and its pending commands. */
static rover_status_t rollback_reconcile(rollback_t *run);

/* Cast down through the checkpoint in both the retained and the current world. */
static rover_status_t rollback_probe(rollback_t *run);

/* Interpolate and apply the spring only to the display graph that the camera follows. */
static rover_status_t rollback_present(rollback_t *run, float elapsed_s);

/* Draw the stage and, after correction, the error and the two query results. */
static rover_status_t rollback_hud(const rollback_t *run);

/* Describe a historical or live ray result. */
static const char *rollback_hit_label(bool hit);

/* Reject truncated lines before sending them to the renderer. */
static rover_status_t rollback_line(rollback_panel_t *out, const char *text, int length);

rover_status_t rollback_create(rollback_t **out, rover_t *rover)
{
    if (!out || !rover)
        return ROVER_ERR_ARG;
    *out = NULL;
    rollback_t *run = calloc(1, sizeof(*run));
    if (!run)
        return ROVER_ERR_BOOT;
    run->rover = rover;
    run->scene = rover->scene;
    run->world = rover->physics;
    run->world.scene = &run->scene;
    run->input = rover->input;
    input_script_enable(&run->input, true);
    input_script_axis(&run->input, DEMO_ACTION_FORWARD, 1);
    run->wheels = rover->demo.wheels;
    run->player = rover->control;
    run->player.cfg.scene = &run->scene;
    run->player.cfg.physics = &run->world;
    run->player.cfg.input = &run->input;
    if (!run->player.vehicle_enabled || rollback_save(run, &run->start) != ROVER_OK ||
        rollback_start(run) != ROVER_OK) {
        rollback_destroy(run);
        return ROVER_ERR_BOOT;
    }
    *out = run;
    return ROVER_OK;
}

void rollback_destroy(rollback_t *run)
{
    free(run);
}

rover_status_t rollback_frame(rollback_t *run, bool self_test)
{
    if (!run)
        return ROVER_ERR_ARG;
    rover_t *rover = run->rover;
    size_t steps = ROLLBACK_ACK;
    float elapsed_s = rover->timestep.cfg.step_s;
    if (!self_test) {
        elapsed_s = rover_elapsed_s(rover);
        if (timestep_advance(&rover->timestep, &steps, elapsed_s) != TIMESTEP_OK)
            return ROVER_ERR_STEP;
    }
    for (size_t i = 0; i < steps; ++i)
        ROVER_TRY(rollback_step(run));
    ROVER_TRY(rollback_present(run, elapsed_s));
    if (self_test && !rollback_is_corrected(run))
        return ROVER_ERR_STEP;
    ROVER_TRY(rover_draw(rover, false));
    ROVER_TRY(rollback_hud(run));
    run->presented = true;
    return ROVER_OK;
}

static rover_status_t rollback_save(const rollback_t *run, rollback_checkpoint_t *out)
{
    assert(run && out);
    if (control_save(&run->player, &out->player) != CONTROL_OK)
        return ROVER_ERR_STEP;
    out->wheels = run->wheels;
    return ROVER_OK;
}

static bool rollback_is_corrected(const rollback_t *run)
{
    assert(run && run->tick == ROLLBACK_ACK);
    const wheel_motion_t *saved = &run->saved.wheels;
    const wheel_motion_t *live = &run->wheels;
    return run->past_hit && !run->live_hit && run->sampled == ROLLBACK_SAVE &&
           run->replayed == ROLLBACK_DELAY && run->correction_m > 0 &&
           saved->distance_m > 0 && live->distance_m > saved->distance_m &&
           saved->steer_rad < 0 && live->steer_rad > 0 &&
           live->steer_rad == run->predicted.steer_rad &&
           fabsf(live->distance_m - run->predicted.distance_m) <= ROLLBACK_TRAVEL_TOLERANCE_M;
}

static rover_status_t rollback_start(rollback_t *run)
{
    assert(run && run->tick <= ROLLBACK_REPEAT);
    run->presented = false;
    run->tick = 0;
    run->replayed = 0;
    run->error = (ease_spring_vec_t){0};
    if (physics_history_init(&run->history, run->frames, ROLLBACK_FRAMES) != PHYSICS_OK)
        return ROVER_ERR_STEP;
    return rollback_restore(run, &run->start);
}

static rover_status_t rollback_restore(rollback_t *run, const rollback_checkpoint_t *checkpoint)
{
    assert(run && run->rover && checkpoint);
    const rover_t *rover = run->rover;
    const demo_t *demo = &rover->demo;
    if (control_restore(&run->player, &checkpoint->player) != CONTROL_OK)
        return ROVER_ERR_STEP;
    run->wheels = checkpoint->wheels;
    if (wheel_rig_reset(&run->scene, &demo->terrain, &demo->rig, run->wheels) != WHEEL_OK)
        return ROVER_ERR_STEP;
    scene_update(&run->scene);
    return ROVER_OK;
}

static rover_status_t rollback_step(rollback_t *run)
{
    assert(run && run->tick < ROLLBACK_REPEAT);
    ++run->tick;
    if (run->tick == ROLLBACK_REPEAT)
        return rollback_start(run);
    if (run->tick > ROLLBACK_ACK)
        return ROVER_OK;

    ROVER_TRY(rollback_drive(run, run->tick));
    if (run->tick < ROLLBACK_SAVE)
        return ROVER_OK;
    if (run->tick == ROLLBACK_SAVE) {
        ROVER_TRY(rollback_save(run, &run->saved));
        if (physics_history_record(&run->history, &run->world, run->tick) != PHYSICS_OK)
            return ROVER_ERR_STEP;
        return ROVER_OK;
    }

    /* Only the predicted position drifts while the checkpoint is in flight. */
    size_t node = run->player.node.slot;
    vec3_t predicted = run->scene.nodes[node].position;
    predicted.x += ROLLBACK_DRIFT_M;
    if (scene_set_position(&run->scene, node, predicted) != SCENE_OK)
        return ROVER_ERR_STEP;
    scene_update(&run->scene);
    if (run->tick == ROLLBACK_ACK)
        return rollback_reconcile(run);
    return ROVER_OK;
}

static rover_status_t rollback_drive(rollback_t *run, size_t tick)
{
    assert(run && run->rover && tick > 0 && tick <= ROLLBACK_ACK);
    const rover_t *rover = run->rover;
    float steer = tick <= ROLLBACK_SAVE ? ROLLBACK_STEER : -ROLLBACK_STEER;
    input_script_axis(&run->input, DEMO_ACTION_STEER, steer);
    vec3_t before = run->scene.nodes[run->player.node.slot].position;
    float step_s = rover->timestep.cfg.step_s;
    physics_step_context_t step = {.scratch = &run->scratch, .terrain = &rover->demo.terrain};
    if (scene_snapshot(&run->scene) != SCENE_OK ||
        control_latch(&run->player) != CONTROL_OK ||
        control_drive(&run->player, step_s) != CONTROL_OK ||
        physics_step_single(&run->world, run->player.body, step, step_s) != PHYSICS_OK ||
        demo_sync_wheels(&rover->demo, &run->wheels, &run->player, before) != DEMO_OK)
        return ROVER_ERR_STEP;
    scene_update(&run->scene);
    return ROVER_OK;
}

static rover_status_t rollback_reconcile(rollback_t *run)
{
    assert(run && run->rover && run->tick == ROLLBACK_ACK && !run->replayed);
    size_t node = run->player.node.slot;
    rover_t *rover = run->rover;
    /* Keep the last visible pose across the restore. The one-frame test has no
     * preceding draw, so sample the uncorrected display at its current phase. */
    if (!run->presented) {
        float alpha = timestep_alpha(&rover->timestep);
        if (scene_interpolate(&run->scene, &rover->presentation, alpha) != SCENE_OK)
            return ROVER_ERR_STEP;
    }
    vec3_t drawn = rover->presentation.nodes[node].position;
    run->predicted = run->wheels;
    ROVER_TRY(rollback_restore(run, &run->saved));
    for (size_t tick = ROLLBACK_SAVE + 1; tick <= run->tick; ++tick) {
        ROVER_TRY(rollback_drive(run, tick));
        if (physics_history_record(&run->history, &run->world, tick) != PHYSICS_OK)
            return ROVER_ERR_STEP;
        ++run->replayed;
    }
    vec3_t corrected = run->scene.nodes[node].position;
    if (control_correct(&run->error, drawn, corrected, ROLLBACK_SNAP_M) != CONTROL_OK)
        return ROVER_ERR_STEP;
    run->correction_m = vec_length(run->error.value);
    return rollback_probe(run);
}

static rover_status_t rollback_probe(rollback_t *run)
{
    assert(run && run->replayed == ROLLBACK_DELAY);
    /* The box still covers its old centre. Probe just inside its trailing edge. */
    const control_state_t *saved = &run->saved.player;
    vec3_t tail = saved->position;
    tail.z += saved->body.half_m.z - ROLLBACK_TAIL_INSET_M;
    physics_ray_t ray = {
        .start = vec_add(tail, ROLLBACK_ABOVE_M),
        .delta = ROLLBACK_DOWN_M, .ignore_node = NN_NONE, .ignore_triggers = true
    };
    physics_rewind_t sample = {.tick = ROLLBACK_SAVE, .ignore = NN_REF_NONE};
    physics_segment_hit_t past = {0};
    physics_segment_hit_t live = {0};
    if (physics_history_cast(&run->history, &past, &sample, ray) != PHYSICS_OK ||
        physics_cast_segment_hit(&live, &run->world, ray) != PHYSICS_OK)
        return ROVER_ERR_STEP;
    run->sampled = sample.sampled;
    run->past_hit = past.body.slot == saved->ref.slot &&
                    past.body.generation == saved->ref.generation;
    run->live_hit = !nn_ref_is_none(live.body);
    return ROVER_OK;
}

static rover_status_t rollback_present(rollback_t *run, float elapsed_s)
{
    assert(run && run->rover && elapsed_s >= 0);
    rover_t *rover = run->rover;
    /* rover->scene is our display graph. rover_draw must copy it at full
     * weight. Once replay ends the spring starts at the last drawn position. */
    assert(rover->render_alpha == 1);
    float alpha = 1;
    if (run->tick < ROLLBACK_ACK)
        alpha = timestep_alpha(&rover->timestep);
    if (scene_interpolate(&run->scene, &rover->scene, alpha) != SCENE_OK)
        return ROVER_ERR_STEP;
    control_frame_t frame = {
        .position = rover->scene.nodes[run->player.node.slot].position,
        .frequency_hz = ROLLBACK_FREQUENCY_HZ, .dt_s = elapsed_s
    };
    if (control_present(&run->player, &rover->scene, &run->error, frame) != CONTROL_OK ||
        demo_finish_frame(&rover->demo, elapsed_s) != DEMO_OK)
        return ROVER_ERR_STEP;
    return ROVER_OK;
}

static rover_status_t rollback_hud(const rollback_t *run)
{
    assert(run && run->rover && run->tick < ROLLBACK_REPEAT);
    static const vec3_t background = {.x = 0.04f, .y = 0.10f, .z = 0.14f};
    hud_rect_t panel = {.x = 16, .y = 48, .width = 288, .height = 24};
    if (run->tick >= ROLLBACK_ACK)
        panel.height += ROLLBACK_LINE_PX + ROLLBACK_LINE_PX;
    rover_t *rover = run->rover;
    rollback_panel_t out = {
        .renderer = &rover->renderer,
        .view = {.scale = window_display_scale(rover->window)},
        .line = {.x = 24, .y = 55, .pixel_size = 2, .color = {.x = 1, .y = 1, .z = 1}}
    };
    window_drawable_size(rover->window, &out.view.width_px, &out.view.height_px);
    if (render_draw_hud_rect(out.renderer, out.view, panel, background) != RENDER_OK)
        return ROVER_ERR_DRAW;

    char text[ROLLBACK_BYTES] = {0};
    /* snprintf returns a signed length, negative on failure. */
    int length = 0;
    if (run->tick < ROLLBACK_ACK) {
        const char *phase = run->tick < ROLLBACK_SAVE ? "CHECKPOINT AT" : "SAVED AT";
        length = snprintf(text, sizeof(text), "PREDICT %zu  %s %d", run->tick, phase,
                          ROLLBACK_SAVE);
        return rollback_line(&out, text, length);
    }
    length = snprintf(text, sizeof(text), "RESTORED %d  SOLO REPLAY %zu", ROLLBACK_SAVE,
                      run->replayed);
    ROVER_TRY(rollback_line(&out, text, length));
    length = snprintf(text, sizeof(text), "DISPLAY OFFSET %.1f / %.1f CM",
                      vec_length(run->error.value) * ROLLBACK_CM_PER_M,
                      run->correction_m * ROLLBACK_CM_PER_M);
    ROVER_TRY(rollback_line(&out, text, length));
    length = snprintf(text, sizeof(text), "HISTORY %" PRIu64 " %s  LIVE %d %s", run->sampled,
                      rollback_hit_label(run->past_hit), ROLLBACK_ACK,
                      rollback_hit_label(run->live_hit));
    return rollback_line(&out, text, length);
}

static const char *rollback_hit_label(bool hit)
{
    return hit ? "HIT" : "CLEAR";
}

static rover_status_t rollback_line(rollback_panel_t *out, const char *text, int length)
{
    assert(out && out->renderer && text);
    if (length < 0 || length >= ROLLBACK_BYTES)
        return ROVER_ERR_DRAW;
    if (render_draw_hud_text(out->renderer, out->view, text, out->line) != RENDER_OK)
        return ROVER_ERR_DRAW;
    out->line.y += ROLLBACK_LINE_PX;
    return ROVER_OK;
}
