/* Deterministic timing decisions without a clock or graphics context. */

#include <stddef.h>

#include "nn3d/calibration.h"
#include "test.h"

void test_calibration_run(void)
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
    run.elapsed_ns[CALIBRATION_REUSE_LINES][0] = 0;
    test_check(calibration_choose(&run) == CALIBRATION_SINGLE_INSTANCE, "unused path ineligible");
    uint64_t *sample = &run.elapsed_ns[CALIBRATION_SINGLE_INSTANCE][0];
    *sample = 3200000;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "one slow round blocks a win");
    *sample = 2860000;
    test_check(calibration_choose(&run) == CALIBRATION_DEFAULT, "less than five percent gain");
    run.elapsed_ns[CALIBRATION_DEFAULT][0] = 500000;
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
