/* Deterministic timing decisions without a clock or graphics context. */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/host.h"
#include "nn3d/render.h"
#include "test.h"

typedef enum {
    TRIAL_WIN,
    TRIAL_SLOW,
    TRIAL_ZERO,
    TRIAL_STUCK,
    TRIAL_BACKWARD,
    TRIAL_FAILED_DRAW
} trial_mode_t;

typedef struct {
    renderer_t *renderer;
    trial_mode_t mode;
    unsigned draws;
} trial_t;

/* Only the headless executable supplies the clock and readback stubs. */
static uint64_t trial_clock_ns;

/* Check all six pairs and choose by total rather than enumeration order. */
static void test_calibration_choices(void);

/* Check uncertainty and invalid reports with just one eligible candidate. */
static void test_calibration_limits(calibration_report_t run);

/* Run the real calibration loop and check both its draw count and installed path. */
static void test_calibration_trial(renderer_t *renderer, trial_mode_t mode, unsigned draws,
                                   calibration_path_t expected);

/* Simulate per-path work and a mid-run fault on demand. */
static bool test_calibration_draw(void *context);

void test_calibration_run(void)
{
    test_calibration_choices();
    renderer_t *renderer = calloc(1, sizeof(*renderer));
    if (!test_check(renderer != NULL, "allocate calibration fixture"))
        return;
    renderer->line_vbo = 1;
    test_calibration_trial(renderer, TRIAL_WIN, CALIBRATION_FRAMES, CALIBRATION_SINGLE_INSTANCE);
    test_calibration_trial(renderer, TRIAL_SLOW, 3, CALIBRATION_DEFAULT);
    test_calibration_trial(renderer, TRIAL_ZERO, 0, CALIBRATION_DEFAULT);
    test_calibration_trial(renderer, TRIAL_STUCK, CALIBRATION_FRAMES, CALIBRATION_DEFAULT);
    test_calibration_trial(renderer, TRIAL_BACKWARD, 9, CALIBRATION_DEFAULT);
    test_calibration_trial(renderer, TRIAL_FAILED_DRAW, 9, CALIBRATION_DEFAULT);
    free(renderer);
}

uint64_t host_ticks_ns(void)
{
    return trial_clock_ns;
}

bool render_device_is_ok(void)
{
    return true;
}

render_status_t render_read_rgba(uint8_t *out_pixels, int32_t width_px, int32_t height_px)
{
    enum { RGBA_BYTES = 4 };
    if (!out_pixels || width_px != 1 || height_px != 1)
        return RENDER_ERR_ARG;
    memset(out_pixels, 0, RGBA_BYTES);
    return RENDER_OK;
}

static void test_calibration_choices(void)
{
    calibration_report_t run = {
        .matched_frames = CALIBRATION_FRAMES, .duration_ns = 75000000,
        .elapsed_ns = {
            [CALIBRATION_DEFAULT] = {3000000, 3100000, 3000000, 3000000, 3000000, 3200000},
            [CALIBRATION_SINGLE_INSTANCE] = {2500000, 2500000, 2500000, 2600000, 2500000, 2400000},
            [CALIBRATION_REUSE_LINES] = {2400000, 2200000, 2400000, 2500000, 2400000, 2300000}
        }
    };
    test_check(calibration_choose(NULL) == CALIBRATION_DEFAULT, "missing calibration data");
    test_check(calibration_choose(&run) == CALIBRATION_REUSE_LINES, "lowest qualified total");
    run.elapsed_ns[CALIBRATION_REUSE_LINES][5] = 3150000;
    test_check(calibration_choose(&run) == CALIBRATION_SINGLE_INSTANCE, "last pair must qualify");
    run.elapsed_ns[CALIBRATION_REUSE_LINES][5] = 2300000;
    run.elapsed_ns[CALIBRATION_SINGLE_INSTANCE][1] = 1000000;
    test_check(calibration_choose(&run) == CALIBRATION_SINGLE_INSTANCE, "first path wins on total");
    run.elapsed_ns[CALIBRATION_SINGLE_INSTANCE][1] = 2500000;
    run.elapsed_ns[CALIBRATION_REUSE_LINES][0] = 0;
    test_check(calibration_choose(&run) == CALIBRATION_SINGLE_INSTANCE, "unused path ineligible");
    test_calibration_limits(run);
}

static void test_calibration_limits(calibration_report_t run)
{
    uint64_t *sample = &run.elapsed_ns[CALIBRATION_SINGLE_INSTANCE][0];
    *sample = 3200000;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "one slow round blocks a win");
    *sample = 2860000;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "less than five percent gain");
    run.elapsed_ns[CALIBRATION_DEFAULT][0] = 500000;
    *sample = 400000;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "exact noise margin is uncertain");
    *sample = 420000;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "within clock noise");
    *sample = 0;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "no candidate timer");
    *sample = 300000;
    run.elapsed_ns[CALIBRATION_DEFAULT][0] = UINT64_MAX;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "invalid reference timing");
    run.elapsed_ns[CALIBRATION_DEFAULT][0] = 500000;
    run.matched_frames--;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "missing image comparison");
    run.matched_frames++;
    run.duration_ns = CALIBRATION_BUDGET_NS + 1;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "startup budget exhausted");
}

static void test_calibration_trial(renderer_t *renderer, trial_mode_t mode, unsigned draws,
                                   calibration_path_t expected)
{
    static const char *const cases[] = {
        "install clear winner", "stop after three 100 ms draws", "zero clock skips drawing",
        "stuck clock cannot win", "abort on clock reversal", "abort on failed ninth draw"
    };
    assert(renderer);
    trial_t trial = {.renderer = renderer, .mode = mode};
    render_calibration_t frame = {
        .width_px = 1, .height_px = 1, .draw = test_calibration_draw, .context = &trial
    };
    trial_clock_ns = mode == TRIAL_ZERO ? 0 : 1;
    renderer->submission = CALIBRATION_REUSE_LINES;
    calibration_report_t report;
    calibration_path_t path = render_calibrate(renderer, &frame, &report);
    test_check(trial.draws == draws && path == expected && renderer->submission == expected,
               cases[mode]);
    if (mode == TRIAL_STUCK)
        test_check(report.matched_frames == CALIBRATION_FRAMES, "verify images on repeated ticks");
}

static bool test_calibration_draw(void *context)
{
    static const uint64_t costs_ns[CALIBRATION_PATHS] = {3000000, 1000000, 2000000};
    trial_t *trial = context;
    assert(trial && trial->renderer);
    trial->draws++;
    trial->renderer->submission_used = true;
    if (trial->draws == 9 && trial->mode == TRIAL_FAILED_DRAW)
        return false;
    if (trial->draws == 9 && trial->mode == TRIAL_BACKWARD)
        trial_clock_ns--;
    else if (trial->mode == TRIAL_SLOW)
        trial_clock_ns += 100000000;
    else if (trial->mode != TRIAL_STUCK)
        trial_clock_ns += costs_ns[trial->renderer->submission];
    return true;
}
