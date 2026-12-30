/* Separates graphics work from presentation cadence when adapting the scene. */

#include <assert.h>
#include <limits.h>

#include "nn3d/quality.h"

enum {
    QUALITY_SLOW_WINDOW = 32,
    QUALITY_MIN_WORK_SAMPLES = 8,
    QUALITY_FAST_FRAMES = 120,
    QUALITY_SETTLE_FRAMES = 24,
    QUALITY_CADENCE_FRAMES = 48,
    QUALITY_CADENCE_GAP_FRAMES = 6,
    QUALITY_MIN_PERCENT = 50,
    QUALITY_PERCENT = 100
};

_Static_assert(sizeof(uint32_t) * CHAR_BIT == QUALITY_SLOW_WINDOW,
               "Slow history must hold exactly one work window");

/* Zero keeps the default. Explicit scales range from half to full size. */
static bool quality_is_scale_valid(uint8_t percent);

/* Clear work evidence and give the renderer time to settle after a tier change. */
static void quality_change(quality_t *quality, quality_level_t level);

/* Consume a settling frame before allowing more observations. */
static bool quality_settling(quality_t *quality);

/* Update scene workload evidence without making a tier decision. */
static void quality_record_work(quality_t *quality, uint64_t elapsed_ns);

/* Choose the next tier from accumulated workload observations. */
static quality_level_t quality_choose(quality_t *quality);

/* Returns true if enough fresh observations confirm workload saturation. */
static bool quality_overloaded(const quality_t *quality);

/* Reduce quality by one tier, from a tier above low. */
static void quality_reduce(quality_t *quality);

/* Count over-budget observations in the fixed-size sliding window. */
static size_t quality_slow_count(uint32_t history);

/* Returns this frame's highest available work measurement. */
static uint64_t quality_elapsed(quality_frame_t frame);

/* Detect a cadence discontinuity and clear evidence when work confirms the gap. */
static bool quality_skip_gap(quality_t *quality, quality_frame_t frame, uint64_t elapsed_ns);

/* Suppress workload evidence from frames without usable GPU timings. */
static uint64_t quality_work(const quality_t *quality, quality_frame_t frame, uint64_t elapsed_ns);

/* Apply workload policy when the initial cadence window allows a tier decision. */
static quality_level_t quality_sample_cadence(quality_t *quality, uint64_t cadence_ns,
                                             uint64_t work_ns);

/* Record one frame interval. Returns true when a full window misses the target. */
static bool quality_cadence_missed(quality_t *quality, uint64_t cadence_ns);

int32_t quality_scene_pixels(int32_t pixels, uint8_t percent)
{
    if (pixels <= 0 || !quality_is_scale_valid(percent))
        return 0;
    if (!percent)
        return pixels;
    int64_t numerator = (int64_t)pixels * percent;
    return (int32_t)((numerator + QUALITY_PERCENT - 1) / QUALITY_PERCENT);
}

quality_status_t quality_init(quality_t *quality, quality_cfg_t cfg)
{
    if (!quality || cfg.level < QUALITY_LOW || cfg.level > QUALITY_HIGH)
        return QUALITY_ERR_ARG;
    if (cfg.budget_ns && (!cfg.overload_percent || cfg.overload_percent > QUALITY_PERCENT ||
                          !cfg.recovery_percent || cfg.recovery_percent > QUALITY_PERCENT))
        return QUALITY_ERR_ARG;
    if (cfg.fallback_budget_ns && (!cfg.budget_ns || cfg.fallback_budget_ns <= cfg.budget_ns ||
                                   !cfg.cadence_miss_percent ||
                                   cfg.cadence_miss_percent > QUALITY_PERCENT))
        return QUALITY_ERR_ARG;
    for (size_t i = 0; i <= QUALITY_HIGH; ++i) {
        if (!quality_is_scale_valid(cfg.scene_percent[i]))
            return QUALITY_ERR_ARG;
    }
    *quality = (quality_t){.cfg = cfg, .budget_ns = cfg.budget_ns, .level = cfg.level};
    return QUALITY_OK;
}

void quality_interrupt(quality_t *quality)
{
    assert(quality != NULL);
    quality->slow_history = 0;
    quality->work_count = 0;
    quality->fast_count = 0;
    quality->cadence_count = 0;
    quality->cadence_misses = 0;
    quality->cadence_ready = false;
    quality->previous_draw_ns = 0;
}

quality_level_t quality_sample(quality_t *quality, uint64_t elapsed_ns)
{
    assert(quality != NULL);
    if (!quality->budget_ns || !elapsed_ns || quality_settling(quality))
        return quality->level;
    quality_record_work(quality, elapsed_ns);
    return quality_choose(quality);
}

quality_level_t quality_sample_frame(quality_t *quality, quality_frame_t frame)
{
    assert(quality != NULL);
    if (!quality->budget_ns)
        return quality->level;

    uint64_t elapsed_ns = quality_elapsed(frame);
    if (quality_skip_gap(quality, frame, elapsed_ns))
        return quality->level;

    uint64_t work_ns = quality_work(quality, frame, elapsed_ns);
    if (!quality->cfg.fallback_budget_ns || quality->budget_ns == quality->cfg.fallback_budget_ns)
        return quality_sample(quality, work_ns);
    return quality_sample_cadence(quality, frame.cadence_ns, work_ns);
}

static bool quality_is_scale_valid(uint8_t percent)
{
    return !percent || (percent >= QUALITY_MIN_PERCENT && percent <= QUALITY_PERCENT);
}

static void quality_change(quality_t *quality, quality_level_t level)
{
    assert(quality != NULL);
    quality->cooldown = quality->level == level ? 0 : QUALITY_SETTLE_FRAMES;
    quality->level = level;
    quality_interrupt(quality);
}

static bool quality_settling(quality_t *quality)
{
    assert(quality != NULL);
    if (!quality->cooldown)
        return false;
    quality->cooldown--;
    return true;
}

static void quality_record_work(quality_t *quality, uint64_t elapsed_ns)
{
    assert(quality != NULL);
    /* Split the product so computing ceil(budget * share / 100) cannot overflow. */
    uint64_t share = quality->cfg.recovery_percent;
    uint64_t whole = quality->budget_ns / QUALITY_PERCENT * share;
    uint64_t fraction = quality->budget_ns % QUALITY_PERCENT * share;
    uint64_t fast_limit = whole + (fraction + QUALITY_PERCENT - 1) / QUALITY_PERCENT;
    bool slow = elapsed_ns > quality->budget_ns;
    quality->slow_history = (quality->slow_history << 1) | (uint32_t)slow;
    if (quality->work_count < QUALITY_SLOW_WINDOW)
        quality->work_count++;
    if (elapsed_ns >= fast_limit)
        quality->fast_count = 0;
    else if (quality->fast_count < QUALITY_FAST_FRAMES)
        quality->fast_count++;
}

static quality_level_t quality_choose(quality_t *quality)
{
    assert(quality != NULL);
    if (quality->level != QUALITY_LOW && quality->work_count == QUALITY_SLOW_WINDOW &&
        quality_overloaded(quality)) {
        quality_reduce(quality);
    } else if (quality->level < quality->cfg.level && quality->fast_count == QUALITY_FAST_FRAMES) {
        quality_change(quality, quality->level == QUALITY_LOW ? QUALITY_BALANCED : QUALITY_HIGH);
    }
    return quality->level;
}

static bool quality_overloaded(const quality_t *quality)
{
    return quality->work_count >= QUALITY_MIN_WORK_SAMPLES &&
           quality_slow_count(quality->slow_history) * QUALITY_PERCENT >=
               quality->work_count * quality->cfg.overload_percent;
}

static void quality_reduce(quality_t *quality)
{
    assert(quality != NULL);
    assert(quality->level > QUALITY_LOW);
    quality_change(quality, quality->level == QUALITY_HIGH ? QUALITY_BALANCED : QUALITY_LOW);
}

static size_t quality_slow_count(uint32_t history)
{
    size_t count = 0;
    while (history != 0) {
        history &= history - 1;
        count++;
    }
    return count;
}

static uint64_t quality_elapsed(quality_frame_t frame)
{
    if (frame.gpu_fresh && frame.gpu_ns > frame.cpu_ns)
        return frame.gpu_ns;
    return frame.cpu_ns;
}

static bool quality_skip_gap(quality_t *quality, quality_frame_t frame, uint64_t elapsed_ns)
{
    assert(quality != NULL);
    uint64_t budget = quality->cfg.fallback_budget_ns;
    if (!budget)
        budget = quality->budget_ns;
    if (elapsed_ns > budget || budget > UINT64_MAX / QUALITY_CADENCE_GAP_FRAMES ||
        frame.cadence_ns <= budget * QUALITY_CADENCE_GAP_FRAMES)
        return false;

    /* Pending GPU work cannot distinguish overload from a presentation gap. */
    if (!frame.gpu_supported || frame.gpu_fresh)
        quality_interrupt(quality);
    return true;
}

static uint64_t quality_work(const quality_t *quality, quality_frame_t frame, uint64_t elapsed_ns)
{
    /* Pending queries add no evidence of GPU headroom. CPU overload still counts. */
    if (frame.gpu_supported && !frame.gpu_fresh && elapsed_ns <= quality->budget_ns)
        return 0;
    return elapsed_ns;
}

static quality_level_t quality_sample_cadence(quality_t *quality, uint64_t cadence_ns,
                                             uint64_t work_ns)
{
    assert(quality != NULL);
    if (quality_settling(quality))
        return quality->level;
    if (work_ns)
        quality_record_work(quality, work_ns);

    if (quality_cadence_missed(quality, cadence_ns)) {
        if (quality->level != QUALITY_LOW && quality_overloaded(quality)) {
            quality_reduce(quality);
        } else {
            quality->budget_ns = quality->cfg.fallback_budget_ns;
            quality_change(quality, quality->level);
        }
    } else if (quality->cadence_ready && work_ns) {
        return quality_choose(quality);
    }
    return quality->level;
}

static bool quality_cadence_missed(quality_t *quality, uint64_t cadence_ns)
{
    assert(quality != NULL);
    if (!cadence_ns)
        return false;
    quality->cadence_count++;
    if (cadence_ns > quality->budget_ns &&
        cadence_ns - quality->budget_ns > quality->cfg.cadence_tolerance_ns)
        quality->cadence_misses++;
    if (quality->cadence_count < QUALITY_CADENCE_FRAMES)
        return false;
    bool missed = quality->cadence_misses * QUALITY_PERCENT >=
                  QUALITY_CADENCE_FRAMES * quality->cfg.cadence_miss_percent;
    quality->cadence_ready = true;
    quality->cadence_count = 0;
    quality->cadence_misses = 0;
    return missed;
}
