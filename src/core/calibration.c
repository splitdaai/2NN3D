/* Select a measured submission path without changing any scene or image settings. */

#include <assert.h>
#include <stddef.h>

#include "nn3d/calibration.h"

enum {
    CALIBRATION_MARGIN_DIVISOR = 20, /* Five percent per pair. */
    CALIBRATION_NOISE_NS = 100000
};

/* Sum a candidate only if it beats every corresponding reference by both margins. */
static uint64_t calibration_score(const calibration_report_t *report, calibration_path_t path);

calibration_path_t calibration_choose(const calibration_report_t *report)
{
    if (!report || report->matched_frames != CALIBRATION_FRAMES ||
        !report->duration_ns || report->duration_ns > CALIBRATION_BUDGET_NS)
        return CALIBRATION_DEFAULT;
    uint64_t fastest = UINT64_MAX;
    calibration_path_t choice = CALIBRATION_DEFAULT;
    for (calibration_path_t path = CALIBRATION_SINGLE_INSTANCE; path < CALIBRATION_PATHS; path++) {
        uint64_t score = calibration_score(report, path);
        if (score < fastest) {
            fastest = score;
            choice = path;
        }
    }
    return choice;
}

static uint64_t calibration_score(const calibration_report_t *report, calibration_path_t path)
{
    assert(report && path > CALIBRATION_DEFAULT && path < CALIBRATION_PATHS);
    uint64_t total = 0;
    for (size_t i = 0; i < CALIBRATION_ROUNDS; i++) {
        uint64_t baseline = report->elapsed_ns[CALIBRATION_DEFAULT][i];
        uint64_t elapsed = report->elapsed_ns[path][i];
        if (!elapsed || elapsed >= baseline || baseline > report->duration_ns)
            return UINT64_MAX;
        uint64_t gain = baseline - elapsed;
        if (gain <= CALIBRATION_NOISE_NS || gain <= baseline / CALIBRATION_MARGIN_DIVISOR)
            return UINT64_MAX;
        total += elapsed;
    }
    return total;
}
