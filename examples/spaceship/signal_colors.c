/* The next gate changes colour as the ship accelerates. Its position stays on the GPU. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

#include "signal_colors.h"

static const vec3_t SIGNAL_IDLE = {0.04f, 0.15f, 0.48f};

/* Place one marker above each gate. Only a new context or origin needs new transforms. */
static bool signals_place(spaceship_signals_t *signals, const spaceship_course_t *course,
                          const scene_t *scene);

/* Dim a completed gate and update the active marker when the pilot's speed changes. */
static bool signals_update(spaceship_signals_t *signals, size_t next, float speed_mps);

bool spaceship_signals_bind(spaceship_signals_t *signals, const spaceship_course_t *course,
                            const spaceship_pilot_t *pilot, render_pass_t *pass)
{
    assert(signals && course && pilot && pass && pass->scene);
    scene_point_t origin = pass->scene->origin;
    if (!signals->tints.count || origin.x != signals->origin.x || origin.y != signals->origin.y ||
        origin.z != signals->origin.z) {
        render_tints_deinit(&signals->tints);
        if (!signals_place(signals, course, pass->scene))
            return false;
    }
    if (!signals_update(signals, pilot->run.next, pilot->state.motion.speed_mps))
        return false;
    pass->batches = &signals->batch;
    pass->batch_count = 1;
    return true;
}

bool spaceship_signals_check(const spaceship_signals_t *signals, size_t frames)
{
    assert(signals);
    uint64_t setup = SPACESHIP_GATE_COUNT * sizeof(instance_t);
    uint64_t sent = signals->tints.submitted_bytes;
    printf("Gate signals submitted %" PRIu64 " bytes including %" PRIu64 " setup.\n", sent, setup);
    return sent == setup + frames * sizeof(vec3_t);
}

static bool signals_place(spaceship_signals_t *signals, const spaceship_course_t *course,
                          const scene_t *scene)
{
    static const float half_m = 0.8f;
    assert(signals && course && scene);
    instance_t items[SPACESHIP_GATE_COUNT];
    for (size_t i = 0; i < SPACESHIP_GATE_COUNT; i++) {
        vec3_t center = course->route.records[i].center;
        scene_point_t point = {center.x, center.y + SPACESHIP_GATE_RADIUS_M, center.z};
        vec3_t local;
        if (scene_to_local(scene, &local, point) != SCENE_OK)
            return false;
        items[i] = (instance_t){.position = local, .tint = SIGNAL_IDLE, .scale = half_m};
        signals->cells[i] = (instance_cell_t){
            .first = i, .count = 1, .centre = local, .max_scale = half_m
        };
    }
    signals->active = NN_NONE;
    signals->origin = scene->origin;
    signals->batch = (render_batch_t){
        .mesh = course->rail, .texture = course->white, .material = scene_material_default(),
        .cells = signals->cells, .cell_count = SPACESHIP_GATE_COUNT,
        .tints = &signals->tints, .count = SPACESHIP_GATE_COUNT
    };
    return render_tints_init(&signals->tints, items, SPACESHIP_GATE_COUNT) == RENDER_OK;
}

static bool signals_update(spaceship_signals_t *signals, size_t next, float speed_mps)
{
    static const vec3_t slow = {3, 0.35f, 0.04f};
    static const vec3_t fast = {0.04f, 3, 0.42f};
    assert(signals);
    size_t old = signals->active;
    if (next == old && signals->speed_mps == speed_mps)
        return true;
    if (old != next && old < SPACESHIP_GATE_COUNT &&
        render_tints_update(&signals->tints, old, &SIGNAL_IDLE, 1) != RENDER_OK)
        return false;
    if (next < SPACESHIP_GATE_COUNT) {
        float mix = vec_clampf(speed_mps / SHIP_FLIGHT.tuning.cruise_mps, 0, 1);
        vec3_t color = vec_add(vec_scale(slow, 1 - mix), vec_scale(fast, mix));
        if (render_tints_update(&signals->tints, next, &color, 1) != RENDER_OK)
            return false;
    }
    signals->active = next;
    signals->speed_mps = speed_mps;
    return true;
}
