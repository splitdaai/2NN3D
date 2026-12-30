#ifndef NN_QUALITY_H
#define NN_QUALITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    QUALITY_OK = 0,
    QUALITY_ERR_ARG
} quality_status_t;

typedef enum {
    QUALITY_LOW = 0,
    QUALITY_BALANCED,
    QUALITY_HIGH
} quality_level_t;

typedef struct {
    quality_level_t level; /* Fixed tier, or starting tier and ceiling when adaptive. */
    uint64_t budget_ns; /* Zero selects a fixed tier. */
    uint64_t fallback_budget_ns; /* Zero disables cadence-based fallback. */
    uint64_t cadence_tolerance_ns; /* Extra interval allowed before counting a cadence miss. */
    unsigned cadence_miss_percent; /* Share of a cadence window that triggers fallback. */
    unsigned overload_percent; /* Minimum share of recent work samples that exceed budget. */
    unsigned recovery_percent; /* Work must stay below this share of budget to recover. */
    /* Optional scene resolution by tier. Zero keeps the percentage supplied by the pass. */
    uint8_t scene_percent[QUALITY_HIGH + 1];
} quality_cfg_t;

/* Map one output dimension to scene pixels, rounded up. Zero percent selects
 * native resolution. A bad dimension or a percent outside [50, 100] returns 0. */
int32_t quality_scene_pixels(int32_t pixels, uint8_t percent);

/* Caller-owned policy. Initialize before sampling. */
typedef struct {
    quality_cfg_t cfg;
    uint64_t budget_ns; /* Active budget. */
    quality_level_t level;
    uint32_t slow_history;
    size_t work_count;
    size_t fast_count;
    size_t cooldown;
    size_t cadence_count;
    size_t cadence_misses;
    bool cadence_ready;
    uint64_t previous_draw_ns; /* Zero before the first measured draw after a break. */
} quality_t;

typedef struct {
    uint64_t cadence_ns; /* Interval between frame starts, including presentation waits. */
    uint64_t cpu_ns; /* Scene submission, excluding presentation waits. */
    uint64_t gpu_ns;
    bool gpu_supported;
    bool gpu_fresh; /* This draw collected a newly completed timing query. */
} quality_frame_t;

/* Reset to cfg.level. Adaptive overload and recovery percentages must be in [1, 100].
 * A nonzero fallback must exceed the initial budget and have a miss percentage in [1, 100].
 * Once chosen it stays active. Each scene percentage must be zero or in [50, 100].
 * Invalid arguments return QUALITY_ERR_ARG and leave storage unchanged. */
quality_status_t quality_init(quality_t *quality, quality_cfg_t cfg);

/* Forget timing evidence across a pause or discontinuity. Keep the current tier and budget.
 * This void API requires an initialized policy and asserts on NULL in debug builds. */
void quality_interrupt(quality_t *quality);

/* Supply a completed workload sample in nanoseconds. Zero is ignored.
 * Sustained overload in a bounded window reduces quality.
 * Restoration takes longer and requires spare time. Returns the level for the next frame.
 * The level has no error value. Pass an initialized policy. Debug builds assert on NULL. */
quality_level_t quality_sample(quality_t *quality, uint64_t elapsed_ns);

/* Observe cadence separately from scene work. A cached GPU value never counts as new work.
 * The level has no error value. Pass an initialized policy. Debug builds assert on NULL. */
quality_level_t quality_sample_frame(quality_t *quality, quality_frame_t frame);

#endif /* NN_QUALITY_H */
