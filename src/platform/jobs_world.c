/* Parallelism is between independent worlds. Preserve each solver's exact pair order. */
#include <math.h>

#include "nn3d/jobs.h"

typedef struct {
    jobs_world_t *worlds;
    float dt_s;
} jobs_tick_t;

/* Run one independent world, keeping its physics status in input order. */
static bool jobs_advance(void *context, size_t index);

jobs_status_t jobs_step(jobs_t *pool, jobs_world_t *worlds, size_t count, float dt_s)
{
    if (!pool || (count && !worlds) || count > JOBS_MAX_WORLDS || !isfinite(dt_s) || dt_s <= 0)
        return JOBS_ERR_ARG;
    for (size_t i = 0; i < count; ++i) {
        const physics_world_t *world = worlds[i].world;
        if (!world || !world->scene || world->count > PHYSICS_MAX_BODIES)
            return JOBS_ERR_ARG;
        /* A duplicate scene also catches a repeated world before any worker writes. */
        for (size_t j = 0; j < i; ++j) {
            if (worlds[j].world->scene == world->scene)
                return JOBS_ERR_ARG;
        }
    }
    jobs_tick_t tick = {.worlds = worlds, .dt_s = dt_s};
    jobs_batch_t batch = {.execute = jobs_advance, .context = &tick, .count = count};
    return jobs_run(pool, batch, NULL);
}

static bool jobs_advance(void *context, size_t index)
{
    jobs_tick_t *tick = context;
    jobs_world_t *item = &tick->worlds[index];
    item->status = physics_step(item->world, item->terrain, tick->dt_s);
    return item->status == PHYSICS_OK;
}
