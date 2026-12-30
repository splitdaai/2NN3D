/* gpu_schedule.c budgets optional submissions using asynchronous whole-draw timing. */

#include <assert.h>

#include "nn3d/gpu_schedule.h"

gpu_schedule_status_t gpu_schedule_begin(gpu_schedule_t *schedule, const perf_render_t *draw,
                                         uint64_t cpu_ns, uint64_t limit_ns)
{
    if (!schedule || !draw)
        return GPU_SCHEDULE_ERR_ARG;
    if (!draw->gpu_supported || !draw->gpu_available || draw->stages_requested ||
        cpu_ns >= limit_ns) {
        *schedule = (gpu_schedule_t){0};
        return GPU_SCHEDULE_OK;
    }

    /* CPU work and the delayed GPU sample may overlap. Charge both conservatively.
     * A pending query can shrink the next grant, but never authorize a new one. */
    uint64_t spare = limit_ns - cpu_ns;
    uint64_t previous = schedule->previous_ns;
    if (!draw->gpu_fresh) {
        schedule->previous_ns = spare < previous ? spare : previous;
        schedule->remaining_ns = 0;
        return GPU_SCHEDULE_OK;
    }

    uint64_t room = draw->gpu_ns < spare ? spare - draw->gpu_ns : 0;
    schedule->remaining_ns = room < previous ? room : previous;
    schedule->previous_ns = room;
    assert(schedule->remaining_ns <= room);
    assert(schedule->remaining_ns <= previous);
    return GPU_SCHEDULE_OK;
}

gpu_schedule_status_t gpu_schedule_claim(gpu_schedule_t *schedule, uint64_t estimate_ns)
{
    if (!schedule || !estimate_ns)
        return GPU_SCHEDULE_ERR_ARG;
    if (estimate_ns > schedule->remaining_ns)
        return GPU_SCHEDULE_DEFER;
    assert(schedule->remaining_ns <= schedule->previous_ns);
    schedule->remaining_ns -= estimate_ns;
    assert(schedule->remaining_ns <= UINT64_MAX - estimate_ns);
    return GPU_SCHEDULE_OK;
}
