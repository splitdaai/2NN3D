/* timestep.c: owns the fixed-step accumulator that paces the simulation. */

#include <assert.h>
#include <math.h>

#include "nn3d/timestep.h"
#include "nn3d/vec.h"

/* Whole steps the accumulator holds, capped at max_steps. */
static size_t timestep_count(const timestep_t *timestep);

/* Removes steps from the accumulator. Empties it when the cap was hit. */
static void timestep_consume(timestep_t *timestep, size_t steps);

timestep_status_t timestep_init(timestep_t *timestep, timestep_cfg_t cfg)
{
    if (timestep == NULL || cfg.max_steps == 0)
        return TIMESTEP_ERR_ARG;
    if (!isfinite(cfg.step_s) || !isfinite(cfg.max_frame_s) ||
        cfg.step_s <= 0.0f || cfg.max_frame_s <= 0.0f)
        return TIMESTEP_ERR_ARG;

    timestep->cfg = cfg;
    timestep->accumulator_s = 0.0f;
    timestep->held_steps = 0;
    return TIMESTEP_OK;
}

timestep_status_t timestep_hold(timestep_t *timestep, size_t steps, size_t cap)
{
    if (timestep == NULL)
        return TIMESTEP_ERR_ARG;
    timestep->held_steps = steps < cap ? steps : cap;
    return TIMESTEP_OK;
}

timestep_status_t timestep_advance(timestep_t *timestep, size_t *out_steps, float frame_s)
{
    if (timestep == NULL || out_steps == NULL || !isfinite(frame_s))
        return TIMESTEP_ERR_ARG;

    timestep->accumulator_s += vec_clampf(frame_s, 0.0f, timestep->cfg.max_frame_s);
    size_t steps = timestep_count(timestep);
    timestep_consume(timestep, steps);
    size_t held = timestep->held_steps < steps ? timestep->held_steps : steps;
    timestep->held_steps -= held;
    *out_steps = steps - held;
    return TIMESTEP_OK;
}

float timestep_alpha(const timestep_t *timestep)
{
    if (timestep == NULL || timestep->cfg.step_s <= 0)
        return 0;
    return vec_clampf(timestep->accumulator_s / timestep->cfg.step_s, 0, 1);
}

static size_t timestep_count(const timestep_t *timestep)
{
    size_t steps = 0;
    float left_s = timestep->accumulator_s;

    assert(timestep->cfg.step_s > 0.0f);
    while (steps < timestep->cfg.max_steps && left_s >= timestep->cfg.step_s) {
        left_s -= timestep->cfg.step_s;
        steps += 1;
    }
    return steps;
}

static void timestep_consume(timestep_t *timestep, size_t steps)
{
    assert(steps <= timestep->cfg.max_steps);
    timestep->accumulator_s -= (float)steps * timestep->cfg.step_s;
    if (steps == timestep->cfg.max_steps)
        timestep->accumulator_s = 0.0f;
    if (timestep->accumulator_s < 0.0f)
        timestep->accumulator_s = 0.0f;
    assert(timestep->accumulator_s >= 0.0f);
}
