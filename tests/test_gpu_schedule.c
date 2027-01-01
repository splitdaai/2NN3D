/* test_gpu_schedule.c checks optional work under delayed, missing and overloaded frames. */

#include "nn3d/gpu_schedule.h"
#include "test.h"

/* Require measured headroom twice before spending it, without saving unused time. */
static void test_gpu_schedule_pressure(void);

/* Avoid stale grants when the query stalls, goes disjoint or covers only a stage. */
static void test_gpu_schedule_pending(void);

/* Reject invalid calls without changing the remaining grant, even at the clock limit. */
static void test_gpu_schedule_bounds(void);

void test_gpu_schedule_run(void)
{
    test_gpu_schedule_pressure();
    test_gpu_schedule_pending();
    test_gpu_schedule_bounds();
}

static void test_gpu_schedule_pressure(void)
{
    gpu_schedule_t schedule = {0};
    perf_render_t draw = {
        .gpu_supported = true, .gpu_available = true, .gpu_fresh = true, .gpu_ns = 50
    };
    test_check(gpu_schedule_begin(&schedule, &draw, 20, 100) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER, "GPU cold start");
    draw.gpu_ns = 0;
    test_check(gpu_schedule_begin(&schedule, &draw, 20, 100) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 31) == GPU_SCHEDULE_DEFER &&
               gpu_schedule_claim(&schedule, 10) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 20) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER, "GPU exact work grant");
    draw.gpu_ns = 80;
    test_check(gpu_schedule_begin(&schedule, &draw, 20, 100) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER, "GPU immediate stop");
    draw.gpu_ns = 10;
    test_check(gpu_schedule_begin(&schedule, &draw, 20, 100) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER &&
               gpu_schedule_begin(&schedule, &draw, 20, 100) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 70) == GPU_SCHEDULE_OK, "GPU recovery");
}

static void test_gpu_schedule_pending(void)
{
    gpu_schedule_t schedule = {0};
    perf_render_t draw = {
        .gpu_supported = true, .gpu_available = true, .gpu_fresh = true, .gpu_ns = 1
    };
    test_check(gpu_schedule_begin(&schedule, &draw, 0, 50) == GPU_SCHEDULE_OK &&
               gpu_schedule_begin(&schedule, &draw, 0, 50) == GPU_SCHEDULE_OK, "GPU unspent grant");
    draw.gpu_fresh = false;
    test_check(gpu_schedule_begin(&schedule, &draw, 45, 50) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER, "GPU stale draw");
    draw.gpu_fresh = true;
    test_check(gpu_schedule_begin(&schedule, &draw, 0, 50) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 6) == GPU_SCHEDULE_DEFER &&
               gpu_schedule_claim(&schedule, 5) == GPU_SCHEDULE_OK, "GPU late result");
    const perf_render_t gaps[] = {
        {.gpu_supported = true}, {0},
        {.gpu_supported = true, .gpu_available = true, .gpu_fresh = true, .stages_requested = true}
    };
    for (size_t i = 0; i < sizeof(gaps) / sizeof(gaps[0]); ++i) {
        test_check(gpu_schedule_begin(&schedule, &gaps[i], 0, 50) == GPU_SCHEDULE_OK &&
                   gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER &&
                   gpu_schedule_begin(&schedule, &draw, 0, 50) == GPU_SCHEDULE_OK &&
                   gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER, "GPU restart");
    }
}

static void test_gpu_schedule_bounds(void)
{
    gpu_schedule_t schedule = {0};
    perf_render_t draw = {.gpu_supported = true, .gpu_available = true, .gpu_fresh = true};
    test_check(gpu_schedule_begin(&schedule, &draw, 0, UINT64_MAX) == GPU_SCHEDULE_OK &&
               gpu_schedule_begin(&schedule, &draw, 0, UINT64_MAX) == GPU_SCHEDULE_OK &&
               gpu_schedule_begin(&schedule, NULL, 1, 2) == GPU_SCHEDULE_ERR_ARG &&
               gpu_schedule_claim(&schedule, 0) == GPU_SCHEDULE_ERR_ARG &&
               gpu_schedule_claim(&schedule, UINT64_MAX) == GPU_SCHEDULE_OK, "GPU max grant");
    draw.gpu_ns = UINT64_MAX;
    test_check(gpu_schedule_begin(&schedule, &draw, 1, UINT64_MAX) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER &&
               gpu_schedule_begin(&schedule, &draw, UINT64_MAX, 0) == GPU_SCHEDULE_OK &&
               gpu_schedule_claim(&schedule, 1) == GPU_SCHEDULE_DEFER, "GPU no wraparound");
}
