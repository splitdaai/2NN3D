/* Headless flight planner. Evaluate independent control choices from the launch pose. */
#include <stdio.h>

#include "nn3d/jobs.h"
#include "pilot.h"

static const float TURN[] = {-0.3f, -0.15f, -0.1f, -0.05f, 0, 0.05f, 0.1f, 0.15f, 0.3f};
enum {
    PLAN_OPTIONS = sizeof(TURN) / sizeof(TURN[0]),
    PLAN_STEPS = 2 * SPACESHIP_PILOT_HZ,
    PLAN_WORKERS = 2,
    PLAN_ARGS = 2
};

typedef struct {
    const gate_course_t *course;
    double split[PLAN_OPTIONS];
} plan_t;

/* Simulate one launch trajectory and record its first crossing, or zero for a miss. */
static bool plan_flight(void *context, size_t option);

/* Score in input order so ties always prefer the same control. */
static bool plan_select(const plan_t *plan);

int main(int argc, char **argv)
{
    spaceship_route_t route;
    size_t line = 0;
    if (argc != PLAN_ARGS || spaceship_route_load(&route, &line, argv[1]) != GATE_OK) {
        fprintf(stderr, "Expected a six-gate route, error at line %zu\n", line);
        return 1;
    }
    jobs_t *pool = NULL;
    if (jobs_create(&pool, PLAN_WORKERS) != JOBS_OK)
        return 1;
    plan_t plan = {.course = &route.course};
    jobs_batch_t batch = {.execute = plan_flight, .context = &plan, .count = PLAN_OPTIONS};
    printf("Evaluating %zu paths with %zu background workers\n", batch.count, jobs_workers(pool));
    jobs_status_t status = jobs_run(pool, batch, NULL);
    if (jobs_destroy(pool) != JOBS_OK || status != JOBS_OK)
        return 1;
    return plan_select(&plan) ? 0 : 1;
}

static bool plan_flight(void *context, size_t option)
{
    plan_t *plan = context;
    spaceship_pilot_t pilot;
    spaceship_pilot_reset(&pilot);
    flight_command_t input = {.throttle = 1, .turn = TURN[option]};
    for (size_t tick = 0; tick < PLAN_STEPS && !pilot.run.next; ++tick) {
        if (!spaceship_replay(&pilot, input, plan->course, SHIP_CLOCK.step_s))
            return false;
    }
    plan->split[option] = pilot.run.gate_s;
    return true;
}

static bool plan_select(const plan_t *plan)
{
    size_t best = PLAN_OPTIONS;
    for (size_t i = 0; i < PLAN_OPTIONS; ++i) {
        if (plan->split[i] > 0 && (best == PLAN_OPTIONS || plan->split[i] < plan->split[best]))
            best = i;
    }
    if (best == PLAN_OPTIONS) {
        fputs("No first-gate crossing within the planning horizon.\n", stderr);
        return false;
    }
    printf("Best launch turn %.2f, first gate %.6f s\n", TURN[best], plan->split[best]);
    return true;
}
