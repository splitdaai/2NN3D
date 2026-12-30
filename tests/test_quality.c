/* Checks bounded quality and cadence adaptation under changing workloads. */

#include "nn3d/quality.h"
#include "test.h"

enum {
    TEST_TARGET_NS = 10000000,
    TEST_FALLBACK_NS = 24000000,
    TEST_TOLERANCE_NS = 1400000,
    TEST_SLOW_NS = TEST_TARGET_NS + 1,
    TEST_FAST_LIMIT_NS = TEST_TARGET_NS * 3 / 4,
    TEST_FAST_NS = TEST_FAST_LIMIT_NS - 1,
    TEST_FALLBACK_FAST_NS = TEST_FALLBACK_NS * 3 / 4 - 1,
    TEST_GAP_NS = TEST_FALLBACK_NS * 6 + 1,
    TEST_LONG_WORK_NS = TEST_GAP_NS - 1,
    TEST_CADENCE_WINDOW = 48,
    TEST_CADENCE_MISSES = 36,
    TEST_SETTLE_FRAMES = 24,
    TEST_WORK_WINDOW = 32,
    TEST_RECOVERY_FRAMES = 120,
    TEST_INVALID_PERCENT = 101,
    TEST_120_HZ_NS = 8333333,
    TEST_RECOVERY_FLOOR_NS = TEST_120_HZ_NS * 3 / 4,
    TEST_GAP_LEAD_FRAMES = 10
};

static const quality_cfg_t test_fixed_budget = {
    .level = QUALITY_HIGH, .budget_ns = TEST_TARGET_NS,
    .overload_percent = 75, .recovery_percent = 75
};

static const quality_cfg_t test_fallback_budget = {
    .level = QUALITY_HIGH, .budget_ns = TEST_TARGET_NS, .fallback_budget_ns = TEST_FALLBACK_NS,
    .cadence_tolerance_ns = TEST_TOLERANCE_NS, .cadence_miss_percent = 75,
    .overload_percent = 75, .recovery_percent = 75
};

/* Initialize a valid fixture or report its setup failure. */
static bool test_quality_init(quality_t *quality, quality_cfg_t cfg);

/* Repeat one workload sample and return the resulting tier. */
static quality_level_t test_quality_feed(quality_t *quality, size_t count, uint64_t elapsed_ns);

/* Repeat one frame sample and return the resulting tier. */
static quality_level_t test_quality_feed_frame(quality_t *quality, size_t count,
                                               quality_frame_t frame);

/* Pin direct workload demand, settle and recovery boundaries. */
static void test_quality_budget(void);

/* Respect the caller's fixed tier, overload and recovery tuning. */
static void test_quality_config(void);

/* Accept the inclusive upper bound for all three shares. */
static void test_quality_full_shares(void);

/* Preserve the last whole nanosecond below a fractional recovery threshold. */
static void test_quality_fractional_budget(void);

/* Distinguish work exactly at budget from overload on a long frame. */
static void test_quality_gap_work(void);

/* Keep missing cadence or pending GPU time out of the corresponding window. */
static void test_quality_missing_evidence(void);

/* Ignore cached GPU times, but still recognize measurable CPU overload. */
static void test_quality_gpu(void);

/* Pin cadence tolerance, miss count and full-window boundaries. */
static void test_quality_cadence_thresholds(void);

/* Wait for cadence evidence before adapting and after settling. */
static void test_quality_cadence_settle(void);

/* Require enough fresh workload samples when presentation cadence misses. */
static void test_quality_cadence_work(void);

/* Recover at the fallback budget after trying lower tiers. */
static void test_quality_cadence_recover(void);

/* Reset accumulated work and cadence evidence on interruptions. */
static void test_quality_interrupt(void);

/* Preserve real workload across pending GPU queries on long frames. */
static void test_quality_delayed_long_gpu(void);

/* Reject each invalid game configuration without replacing an initialized policy. */
static void test_quality_invalid_config(void);

/* Each cadence window counts only its own misses. */
static void test_quality_cadence_reset(void);

/* Confirm that entering fallback discards the old recovery run. */
static void test_quality_fallback_reset(void);

void test_quality_run(void)
{
    test_check(quality_scene_pixels(INT32_MAX, 0) == INT32_MAX &&
               quality_scene_pixels(INT32_MAX, 100) == INT32_MAX, "native resolution");
    test_check(quality_scene_pixels(1, 50) == 1 && quality_scene_pixels(321, 75) == 241 &&
               quality_scene_pixels(1080, 75) == 810, "rounded scene resolution");
    test_check(!quality_scene_pixels(0, 0) && !quality_scene_pixels(-1, 50) &&
               !quality_scene_pixels(10, 49) && !quality_scene_pixels(10, 101),
               "invalid scene resolution");
    test_quality_budget();
    test_quality_config();
    test_quality_full_shares();
    test_quality_fractional_budget();
    test_quality_gap_work();
    test_quality_missing_evidence();
    test_quality_gpu();
    test_quality_cadence_thresholds();
    test_quality_cadence_settle();
    test_quality_cadence_work();
    test_quality_cadence_recover();
    test_quality_interrupt();
    test_quality_delayed_long_gpu();
    test_quality_invalid_config();
    test_quality_cadence_reset();
    test_quality_fallback_reset();
}

static bool test_quality_init(quality_t *quality, quality_cfg_t cfg)
{
    return test_check(quality_init(quality, cfg) == QUALITY_OK, "valid quality config");
}

static quality_level_t test_quality_feed(quality_t *quality, size_t count, uint64_t elapsed_ns)
{
    for (size_t i = 0; i < count; i++)
        quality_sample(quality, elapsed_ns);
    return quality->level;
}

static quality_level_t test_quality_feed_frame(quality_t *quality, size_t count,
                                               quality_frame_t frame)
{
    for (size_t i = 0; i < count; i++)
        quality_sample_frame(quality, frame);
    return quality->level;
}

static void test_quality_budget(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fixed_budget))
        return;
    test_quality_feed(&quality, 9, TEST_TARGET_NS);
    test_check(test_quality_feed(&quality, 23, TEST_SLOW_NS) == QUALITY_HIGH,
               "23 of 32 slow samples do not lower quality");
    test_check(quality_sample(&quality, 0) == QUALITY_HIGH, "missing sample has no effect");
    test_check(quality_sample(&quality, TEST_SLOW_NS) == QUALITY_BALANCED,
               "24 of 32 slow samples lower quality");
    test_check(test_quality_feed(&quality, TEST_SETTLE_FRAMES + TEST_WORK_WINDOW - 1,
                                 TEST_SLOW_NS) == QUALITY_BALANCED, "settle before next step");
    test_check(quality_sample(&quality, TEST_SLOW_NS) == QUALITY_LOW, "second step reaches low");
    test_check(test_quality_feed(&quality, TEST_WORK_WINDOW, TEST_SLOW_NS) == QUALITY_LOW,
               "minimum tier stays bounded");
    test_check(test_quality_feed(&quality, TEST_RECOVERY_FRAMES - 1, TEST_FAST_NS) == QUALITY_LOW,
               "recovery is slower");
    test_check(quality_sample(&quality, TEST_FAST_LIMIT_NS) == QUALITY_LOW,
               "ample time at the exact threshold does not recover");
    test_check(test_quality_feed(&quality, TEST_RECOVERY_FRAMES - 1, TEST_FAST_NS) == QUALITY_LOW,
               "dead band resets the recovery run");
    test_check(quality_sample(&quality, TEST_FAST_NS) == QUALITY_BALANCED,
               "measured headroom restores quality");
    test_check(test_quality_feed(&quality, TEST_SETTLE_FRAMES + TEST_RECOVERY_FRAMES,
                                 TEST_FAST_NS) == QUALITY_HIGH, "headroom restores full quality");
    if (!test_quality_init(&quality, test_fixed_budget))
        return;
    test_check(test_quality_feed(&quality, TEST_WORK_WINDOW - 1, TEST_SLOW_NS) == QUALITY_HIGH,
               "initialization clears timing history");
}

static void test_quality_config(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, (quality_cfg_t){.level = QUALITY_LOW}))
        return;
    test_check(test_quality_feed(&quality, TEST_WORK_WINDOW, UINT64_MAX) == QUALITY_LOW,
               "fixed preset stays low even when overloaded");
    test_check(test_quality_feed_frame(&quality, TEST_RECOVERY_FRAMES,
                                      (quality_frame_t){.cpu_ns = TEST_FAST_NS}) == QUALITY_LOW,
               "fixed preset stays low even with headroom");

    quality_cfg_t cfg = test_fixed_budget;
    cfg.level = QUALITY_BALANCED;
    cfg.overload_percent = 50;
    cfg.recovery_percent = 50;
    if (!test_quality_init(&quality, cfg))
        return;
    test_quality_feed(&quality, 16, TEST_TARGET_NS);
    test_check(test_quality_feed(&quality, 16, TEST_SLOW_NS) == QUALITY_LOW,
               "configured half-share overload lowers quality");
    test_check(test_quality_feed(&quality, TEST_SETTLE_FRAMES + TEST_RECOVERY_FRAMES,
                                 TEST_TARGET_NS / 2) == QUALITY_LOW,
               "configured half-budget threshold prevents recovery");
    test_check(test_quality_feed(&quality, TEST_RECOVERY_FRAMES, TEST_TARGET_NS / 2 - 1) ==
               QUALITY_BALANCED, "configured headroom restores quality");
    test_check(test_quality_feed(&quality, TEST_SETTLE_FRAMES + TEST_RECOVERY_FRAMES, 1) ==
               QUALITY_BALANCED, "configured maximum tier holds");

    cfg = test_fallback_budget;
    cfg.cadence_miss_percent = 50;
    if (!test_quality_init(&quality, cfg))
        return;
    quality_frame_t frame = {.cadence_ns = TEST_FALLBACK_NS, .cpu_ns = TEST_FAST_NS};
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW / 2, frame);
    frame.cadence_ns = TEST_TARGET_NS;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW / 2, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_HIGH,
               "game can configure fallback after half the cadence window misses");
}

static void test_quality_full_shares(void)
{
    quality_t quality = {0};
    quality_cfg_t cfg = test_fallback_budget;
    cfg.overload_percent = 100;
    cfg.recovery_percent = 100;
    cfg.cadence_miss_percent = 100;
    test_check(quality_init(&quality, cfg) == QUALITY_OK, "allow 100 percent for each share");
}

static void test_quality_fractional_budget(void)
{
    quality_t quality = {0};
    quality_cfg_t cfg = test_fixed_budget;
    cfg.budget_ns = TEST_120_HZ_NS;
    if (!test_quality_init(&quality, cfg))
        return;
    test_quality_feed(&quality, TEST_WORK_WINDOW, TEST_SLOW_NS);
    test_quality_feed(&quality, TEST_SETTLE_FRAMES, TEST_SLOW_NS);
    test_quality_feed(&quality, TEST_RECOVERY_FRAMES - 1, TEST_RECOVERY_FLOOR_NS);
    test_check(quality.level == QUALITY_BALANCED, "wait for the last 120 Hz recovery sample");
    test_check(quality_sample(&quality, TEST_RECOVERY_FLOOR_NS) == QUALITY_HIGH,
               "round a fractional recovery threshold up to the next nanosecond");
}

static void test_quality_gap_work(void)
{
    quality_t quality = {0};
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {.cadence_ns = TEST_GAP_NS, .cpu_ns = TEST_FALLBACK_NS};
    quality_sample(&quality, TEST_SLOW_NS);
    quality_sample_frame(&quality, frame);
    test_check(!quality.work_count && !quality.cadence_count,
               "work at the fallback budget still allows a gap to clear history");
    frame.cpu_ns++;
    quality_sample_frame(&quality, frame);
    test_check(quality.work_count == 1 && quality.cadence_misses == 1,
               "one more nanosecond of work explains the long frame");
}

static void test_quality_missing_evidence(void)
{
    quality_t quality = {0};
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {.cpu_ns = TEST_SLOW_NS, .gpu_supported = true};
    test_quality_feed_frame(&quality, TEST_WORK_WINDOW, frame);
    test_check(quality.cadence_count == 0 && quality.work_count == TEST_WORK_WINDOW,
               "zero cadence only contributes work");

    frame.cadence_ns = TEST_TARGET_NS;
    frame.cpu_ns = TEST_TARGET_NS;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW, frame);
    test_check(quality.cadence_ready && quality.level == QUALITY_HIGH,
               "a window ending without a fresh sample cannot act on old overload");
    test_check(quality_sample_frame(&quality, frame) == QUALITY_HIGH,
               "a pending query at the CPU budget is still missing work");
    frame.gpu_fresh = true;
    test_check(quality_sample_frame(&quality, frame) == QUALITY_BALANCED,
               "the first fresh sample acts on preserved overload evidence");
}

static void test_quality_gpu(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fixed_budget))
        return;
    quality_frame_t frame = {
        .cpu_ns = TEST_FAST_NS, .gpu_ns = TEST_SLOW_NS, .gpu_supported = true, .gpu_fresh = true
    };
    quality_sample_frame(&quality, frame);
    frame.gpu_fresh = false;
    test_check(test_quality_feed_frame(&quality, TEST_WORK_WINDOW, frame) == QUALITY_HIGH,
               "repeated cached GPU value counts once");
    frame.gpu_fresh = true;
    test_check(test_quality_feed_frame(&quality, TEST_WORK_WINDOW - 1, frame) == QUALITY_BALANCED,
               "fresh delayed GPU samples count toward overload");

    if (!test_quality_init(&quality, test_fixed_budget))
        return;
    frame.gpu_fresh = false;
    frame.cpu_ns = TEST_SLOW_NS;
    test_check(test_quality_feed_frame(&quality, TEST_WORK_WINDOW, frame) == QUALITY_BALANCED,
               "overloaded CPU samples count while a GPU query is pending");

    if (!test_quality_init(&quality, test_fixed_budget))
        return;
    frame.gpu_ns = TEST_FAST_NS;
    frame.gpu_fresh = true;
    test_check(test_quality_feed_frame(&quality, TEST_WORK_WINDOW, frame) == QUALITY_BALANCED,
               "fresh GPU timing cannot hide slower CPU work");
}

static void test_quality_cadence_thresholds(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {
        .cadence_ns = TEST_TARGET_NS + TEST_TOLERANCE_NS + 1, .cpu_ns = TEST_FAST_NS
    };
    test_quality_feed_frame(&quality, TEST_CADENCE_MISSES - 1, frame);
    frame.cadence_ns--;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - TEST_CADENCE_MISSES + 1, frame);
    test_check(quality.budget_ns == TEST_TARGET_NS,
               "35 misses do not qualify, and the tolerance boundary is not a miss");
    frame.cadence_ns++;
    test_quality_feed_frame(&quality, TEST_CADENCE_MISSES, frame);
    frame.cadence_ns--;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - TEST_CADENCE_MISSES - 1, frame);
    test_check(quality.budget_ns == TEST_TARGET_NS, "cadence decisions wait for a full window");
    quality_sample_frame(&quality, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_HIGH,
               "36 misses at one nanosecond beyond tolerance select fallback at full quality");
}

static void test_quality_cadence_settle(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {.cadence_ns = TEST_TARGET_NS, .cpu_ns = TEST_SLOW_NS};
    test_check(test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - 1, frame) == QUALITY_HIGH,
               "workload alone cannot lower quality before the first cadence window");
    test_check(quality_sample_frame(&quality, frame) == QUALITY_BALANCED,
               "workload can lower quality when the first window completes");
    test_check(test_quality_feed_frame(&quality, TEST_SETTLE_FRAMES + TEST_CADENCE_WINDOW - 1,
                                       frame) == QUALITY_BALANCED,
               "after a tier change the cadence window begins after settling");
    test_check(quality_sample_frame(&quality, frame) == QUALITY_LOW,
               "after settling the next full window can lower quality");
}

static void test_quality_cadence_work(void)
{
    quality_t quality;
    quality_frame_t frame = {
        .cadence_ns = TEST_FALLBACK_NS, .cpu_ns = TEST_FAST_NS,
        .gpu_ns = TEST_SLOW_NS, .gpu_supported = true, .gpu_fresh = true
    };
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    test_quality_feed_frame(&quality, 7, frame);
    frame.gpu_fresh = false;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - 7, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_HIGH,
               "seven fresh workload samples cannot postpone cadence fallback");

    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    frame.gpu_fresh = true;
    test_quality_feed_frame(&quality, 6, frame);
    frame.gpu_ns = TEST_FAST_NS;
    test_quality_feed_frame(&quality, 2, frame);
    frame.gpu_fresh = false;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - 8, frame);
    test_check(quality.budget_ns == TEST_TARGET_NS && quality.level == QUALITY_BALANCED,
               "six of eight overloaded samples qualify for a leaner tier before fallback");

    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_HIGH,
               "missing GPU work evidence cannot postpone fallback");
}

static void test_quality_cadence_recover(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {.cadence_ns = TEST_FALLBACK_NS, .cpu_ns = TEST_SLOW_NS};
    test_check(test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW, frame) == QUALITY_BALANCED,
               "expensive high tier tries balanced before falling back");
    test_check(test_quality_feed_frame(&quality, TEST_SETTLE_FRAMES + TEST_CADENCE_WINDOW,
                                       frame) == QUALITY_LOW, "auto mode tries the last low tier");
    test_quality_feed_frame(&quality, TEST_SETTLE_FRAMES + TEST_CADENCE_WINDOW, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_LOW,
               "persistent slow cadence falls back after trying the available tiers");

    frame.cpu_ns = TEST_FALLBACK_FAST_NS;
    test_check(test_quality_feed_frame(&quality, TEST_RECOVERY_FRAMES - 1, frame) == QUALITY_LOW,
               "fallback still waits for a full recovery run at its own budget");
    test_check(quality_sample_frame(&quality, frame) == QUALITY_BALANCED,
               "fallback recovers at its own cadence and frame budget");
    frame.cadence_ns = TEST_FALLBACK_NS + TEST_TOLERANCE_NS + 1;
    test_check(test_quality_feed_frame(&quality, TEST_SETTLE_FRAMES + TEST_RECOVERY_FRAMES - 1,
                                       frame) == QUALITY_BALANCED,
               "slow presentation after fallback cannot delay workload recovery");
    frame.cadence_ns = TEST_TARGET_NS;
    quality_sample_frame(&quality, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_HIGH,
               "fallback restores the ceiling without reclassifying cadence");
}

static void test_quality_interrupt(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {.cadence_ns = TEST_FALLBACK_NS, .cpu_ns = TEST_SLOW_NS};
    test_quality_feed_frame(&quality, TEST_CADENCE_MISSES, frame);
    quality_interrupt(&quality);
    test_check(!quality.slow_history && !quality.work_count && !quality.fast_count,
               "interrupt clears workload evidence");
    test_check(!quality.cadence_count && !quality.cadence_misses && !quality.cadence_ready,
               "interrupt clears cadence evidence");
    test_check(quality.budget_ns == TEST_TARGET_NS && quality.level == QUALITY_HIGH,
               "interrupt preserves current tier and budget");

    test_quality_feed_frame(&quality, TEST_GAP_LEAD_FRAMES, frame);
    quality_sample_frame(&quality, (quality_frame_t){.cadence_ns = TEST_GAP_NS - 1,
                                                     .cpu_ns = TEST_FAST_NS});
    test_check(quality.cadence_misses == TEST_GAP_LEAD_FRAMES + 1,
               "a gap of exactly six fallback budgets still counts as a miss");
    quality_sample_frame(&quality, (quality_frame_t){.cadence_ns = TEST_GAP_NS,
                                                     .cpu_ns = TEST_FAST_NS});
    test_check(!quality.slow_history && !quality.cadence_misses,
               "long gaps with light work interrupt pending observations");
    frame.cadence_ns = TEST_TARGET_NS;
    frame.cpu_ns = TEST_FAST_NS;
    test_check(test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW, frame) == QUALITY_HIGH,
               "overload from before a gap cannot lower quality after it");
    test_check(quality.budget_ns == TEST_TARGET_NS, "gap itself cannot cause fallback");
}

static void test_quality_delayed_long_gpu(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {
        .cadence_ns = TEST_GAP_NS, .cpu_ns = TEST_FAST_NS,
        .gpu_ns = TEST_LONG_WORK_NS, .gpu_supported = true
    };
    for (size_t i = 0; i < TEST_CADENCE_WINDOW; i++) {
        frame.gpu_fresh = true;
        quality_sample_frame(&quality, frame);
        frame.gpu_fresh = false;
        quality_sample_frame(&quality, frame);
    }
    test_check(quality.budget_ns == TEST_TARGET_NS && quality.level == QUALITY_BALANCED,
               "pending GPU time preserves completed long GPU workload evidence");
}

static void test_quality_invalid_config(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    test_check(quality_init(NULL, test_fallback_budget) == QUALITY_ERR_ARG, "null policy");
    quality_cfg_t bad = test_fallback_budget;
    bad.level = (quality_level_t)-1;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "tier below low");
    bad.level = (quality_level_t)(QUALITY_HIGH + 1);
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "tier above high");
    bad = test_fallback_budget;
    bad.overload_percent = 0;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "missing overload percentage");
    bad.overload_percent = TEST_INVALID_PERCENT;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "excess overload percentage");
    bad = test_fallback_budget;
    bad.recovery_percent = 0;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "missing recovery percentage");
    bad.recovery_percent = TEST_INVALID_PERCENT;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "excess recovery percentage");
    bad = test_fallback_budget;
    bad.budget_ns = 0;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "fallback without target");
    bad.budget_ns = bad.fallback_budget_ns;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "fallback must exceed target");
    bad = test_fallback_budget;
    bad.cadence_miss_percent = 0;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "missing cadence percentage");
    bad.cadence_miss_percent = TEST_INVALID_PERCENT;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "excess cadence percentage");
    bad = test_fallback_budget;
    bad.scene_percent[QUALITY_LOW] = 49;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "invalid future low scene scale");
    bad.scene_percent[QUALITY_LOW] = 50;
    bad.scene_percent[QUALITY_HIGH] = 101;
    test_check(quality_init(&quality, bad) == QUALITY_ERR_ARG, "invalid starting scene scale");
    test_check(quality.budget_ns == TEST_TARGET_NS && quality.cfg.cadence_miss_percent == 75,
               "a rejected config leaves the policy unchanged");
}

static void test_quality_cadence_reset(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t miss = {.cadence_ns = TEST_FALLBACK_NS, .cpu_ns = TEST_FAST_NS};
    quality_frame_t on_time = {.cadence_ns = TEST_TARGET_NS, .cpu_ns = TEST_FAST_NS};
    test_quality_feed_frame(&quality, TEST_CADENCE_MISSES - 1, miss);
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - TEST_CADENCE_MISSES + 1, on_time);
    quality_sample_frame(&quality, miss);
    test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW - 1, on_time);
    test_check(quality.budget_ns == TEST_TARGET_NS, "misses do not carry into the next window");
}

static void test_quality_fallback_reset(void)
{
    quality_t quality;
    if (!test_quality_init(&quality, test_fallback_budget))
        return;
    quality_frame_t frame = {.cadence_ns = TEST_FALLBACK_NS, .cpu_ns = TEST_SLOW_NS};
    test_check(test_quality_feed_frame(&quality, TEST_CADENCE_WINDOW, frame) == QUALITY_BALANCED,
               "sustained overload first lowers the tier");
    frame.cpu_ns = TEST_FAST_NS;
    test_quality_feed_frame(&quality, TEST_SETTLE_FRAMES + TEST_CADENCE_WINDOW, frame);
    test_check(quality.budget_ns == TEST_FALLBACK_NS && quality.level == QUALITY_BALANCED,
               "cadence selects fallback when the new tier has headroom");
    test_check(test_quality_feed_frame(&quality, TEST_RECOVERY_FRAMES - 1, frame) ==
               QUALITY_BALANCED, "the old recovery run cannot count toward fallback recovery");
}
