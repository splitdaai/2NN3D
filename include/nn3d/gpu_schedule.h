#ifndef NN_GPU_SCHEDULE_H
#define NN_GPU_SCHEDULE_H

#include "nn3d/perf.h"

typedef enum {
    GPU_SCHEDULE_OK = 0,
    GPU_SCHEDULE_DEFER,
    GPU_SCHEDULE_ERR_ARG
} gpu_schedule_status_t;

/* Caller-owned. Zero initially or after an interruption. The current allowance
 * never exceeds the spare time observed at the previous fresh whole-draw sample. */
typedef struct {
    uint64_t previous_ns;
    uint64_t remaining_ns;
} gpu_schedule_t;

/* Begin one frame of optional work after submitting all required views. Pass the
 * borrowed stats of a single measured draw, CPU work so far excluding presentation,
 * and the time limit after reserving any desired margin. A zero limit clears history.
 * Return GPU_SCHEDULE_ERR_ARG on NULL, leaving the schedule unchanged. */
gpu_schedule_status_t gpu_schedule_begin(gpu_schedule_t *schedule, const perf_render_t *draw,
                                         uint64_t cpu_ns, uint64_t limit_ns);

/* Call in priority order with a positive cost estimate. Charge on success only.
 * Return GPU_SCHEDULE_DEFER if the task does not fit. Required work must bypass this
 * check. Return GPU_SCHEDULE_ERR_ARG on NULL or a zero estimate. */
gpu_schedule_status_t gpu_schedule_claim(gpu_schedule_t *schedule, uint64_t estimate_ns);

#endif /* NN_GPU_SCHEDULE_H */
