/* test_timestep.c: the fixed-step accumulator that paces the simulation. */

#include <math.h>

#include "nn3d/timestep.h"
#include "test.h"

enum { TIMESTEP_TEST_MAX_STEPS = 5 };

static const float TIMESTEP_TEST_STEP_S = 0.01f;
static const float TIMESTEP_TEST_CLAMP_S = 0.25f;
static const float TIMESTEP_TEST_HALF_STEP_S = 0.005f;
static const float TIMESTEP_TEST_TWO_STEPS_S = 0.025f;
static const float TIMESTEP_TEST_HUGE_S = 10.0f;

/* A started timestep with the test configuration. */
static timestep_t test_timestep_make(void);

/* Partial frames accumulate into whole steps. */
static void test_timestep_accumulates(void);

/* A long frame is clamped and its backlog dropped. */
static void test_timestep_caps(void);

/* Holds consume fixed intervals, including partial frames, without building up a debt. */
static void test_timestep_hold(void);

/* Bad configurations and pointers are rejected. */
static void test_timestep_errors(void);

void test_timestep_run(void)
{
    test_timestep_accumulates();
    test_timestep_caps();
    test_timestep_hold();
    test_timestep_errors();
}

static timestep_t test_timestep_make(void)
{
    timestep_t timestep;
    timestep_cfg_t cfg = {
        .step_s = TIMESTEP_TEST_STEP_S,
        .max_frame_s = TIMESTEP_TEST_CLAMP_S,
        .max_steps = (size_t)TIMESTEP_TEST_MAX_STEPS
    };

    test_check(timestep_init(&timestep, cfg) == TIMESTEP_OK, "timestep init");
    return timestep;
}

static void test_timestep_accumulates(void)
{
    timestep_t timestep = test_timestep_make();
    size_t steps = 1;

    test_check(timestep_advance(&timestep, &steps, TIMESTEP_TEST_HALF_STEP_S) == TIMESTEP_OK,
               "advance half");
    test_check(test_near(timestep_alpha(&timestep), 0.5f), "half-step interpolation");
    test_check(steps == 0, "half a step runs nothing");
    timestep_advance(&timestep, &steps, TIMESTEP_TEST_HALF_STEP_S + TIMESTEP_TEST_HALF_STEP_S);
    test_check(steps == 1, "accumulated time runs one step");
    test_check(test_near(timestep.accumulator_s, TIMESTEP_TEST_HALF_STEP_S),
               "remainder is carried");
    timestep_advance(&timestep, &steps, TIMESTEP_TEST_TWO_STEPS_S);
    test_check(steps == 3, "carried remainder completes a third step");
    timestep_advance(&timestep, &steps, -1.0f);
    test_check(steps == 0, "negative frame counts as zero");
}

static void test_timestep_caps(void)
{
    timestep_t timestep = test_timestep_make();
    size_t steps = 0;

    timestep_advance(&timestep, &steps, TIMESTEP_TEST_HUGE_S);
    test_check(timestep_alpha(&timestep) == 0, "dropped backlog resets interpolation");
    test_check(steps == (size_t)TIMESTEP_TEST_MAX_STEPS, "long frame is capped");
    test_check(test_near(timestep.accumulator_s, 0.0f), "backlog is dropped at the cap");
    timestep_advance(&timestep, &steps, 0.0f);
    test_check(steps == 0, "no steps owed after the cap");
}

static void test_timestep_hold(void)
{
    timestep_t time = test_timestep_make();
    size_t steps = 1;
    test_check(timestep_hold(NULL, 1, 1) == TIMESTEP_ERR_ARG, "hold rejects null clock");
    test_check(timestep_hold(&time, 7, 3) == TIMESTEP_OK, "hold accepts a caller cap");
    test_check(timestep_advance(&time, &steps, NAN) == TIMESTEP_ERR_ARG &&
               steps == 1 && time.held_steps == 3, "invalid frames leave the hold unchanged");
    for (size_t i = 0; i < 3; i++)
        test_check(timestep_advance(&time, &steps, TIMESTEP_TEST_STEP_S) == TIMESTEP_OK &&
                   steps == 0, "hold suppresses exactly one fixed interval");
    timestep_advance(&time, &steps, 0);
    test_check(steps == 0 && time.held_steps == 0, "no catch-up after the last held step");
    timestep_advance(&time, &steps, TIMESTEP_TEST_STEP_S);
    test_check(steps == 1, "normal stepping resumes immediately");
    timestep_hold(&time, 1, 1);
    timestep_advance(&time, &steps, TIMESTEP_TEST_HALF_STEP_S);
    test_check(steps == 0 && time.held_steps == 1 && test_near(timestep_alpha(&time), 0.5f),
               "a partial step interpolates without decrementing the hold");
    timestep_advance(&time, &steps, TIMESTEP_TEST_TWO_STEPS_S);
    test_check(steps == 2 && time.held_steps == 0, "mixed frame consumes only one held step");
    timestep_hold(&time, 7, 7);
    timestep_advance(&time, &steps, TIMESTEP_TEST_HUGE_S);
    test_check(steps == 0 && time.held_steps == 2, "normal frame cap applies during a hold");
    timestep_hold(&time, 0, 1);
    timestep_advance(&time, &steps, TIMESTEP_TEST_STEP_S);
    test_check(steps == 1, "cancelled hold leaves no debt");
    timestep_hold(&time, 1, 1);
    timestep_init(&time, time.cfg);
    test_check(time.held_steps == 0, "reinitializing clears the hold");

    timestep_cfg_t film = {.step_s = 1.0f / 24, .max_frame_s = 1, .max_steps = 5};
    test_check(timestep_init(&time, film) == TIMESTEP_OK &&
               timestep_hold(&time, 2, 2) == TIMESTEP_OK &&
               timestep_advance(&time, &steps, 3 * film.step_s) == TIMESTEP_OK &&
               steps == 1 && time.held_steps == 0 && timestep_alpha(&time) == 0,
               "a three-interval frame spends two held ticks and runs the third");
    test_check(timestep_advance(&time, &steps, nextafterf(film.step_s, 0)) == TIMESTEP_OK &&
               steps == 0 && timestep_alpha(&time) < 1, "a shorter frame still needs more time");
}

static void test_timestep_errors(void)
{
    timestep_t timestep = test_timestep_make();
    timestep_cfg_t bad = { .step_s = 0.0f, .max_frame_s = 1.0f, .max_steps = 1 };
    size_t steps = 0;

    test_check(timestep_init(&timestep, bad) == TIMESTEP_ERR_ARG, "zero step rejected");
    bad.step_s = 1.0f;
    bad.max_steps = 0;
    test_check(timestep_init(&timestep, bad) == TIMESTEP_ERR_ARG, "zero max steps rejected");
    test_check(timestep_init(NULL, bad) == TIMESTEP_ERR_ARG, "init null");
    test_check(timestep_advance(NULL, &steps, 0.0f) == TIMESTEP_ERR_ARG, "advance null");
    test_check(timestep_advance(&timestep, NULL, 0.0f) == TIMESTEP_ERR_ARG, "advance null out");

    bad = timestep.cfg;
    bad.step_s = INFINITY;
    test_check(timestep_init(&timestep, bad) == TIMESTEP_ERR_ARG, "infinite step rejected");
    bad = timestep.cfg;
    bad.max_frame_s = NAN;
    test_check(timestep_init(&timestep, bad) == TIMESTEP_ERR_ARG, "NaN frame cap rejected");
    timestep_advance(&timestep, &steps, TIMESTEP_TEST_HALF_STEP_S);
    steps = 1;
    test_check(timestep_advance(&timestep, &steps, NAN) == TIMESTEP_ERR_ARG &&
               timestep_advance(&timestep, &steps, INFINITY) == TIMESTEP_ERR_ARG &&
               timestep_advance(&timestep, &steps, -INFINITY) == TIMESTEP_ERR_ARG,
               "nonfinite frames rejected");
    test_check(steps == 1 && timestep.accumulator_s == TIMESTEP_TEST_HALF_STEP_S,
               "rejected frame preserves output and remainder");
    test_check(timestep_advance(&timestep, &steps, TIMESTEP_TEST_HALF_STEP_S) == TIMESTEP_OK &&
               steps == 1 && timestep_alpha(&timestep) == 0, "valid timing resumes");
}
