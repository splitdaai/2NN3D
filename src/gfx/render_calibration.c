/* Replay a frozen game frame on the current device before its first presentation. */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/host.h"
#include "nn3d/render.h"

enum {
    CALIBRATION_RGBA = 4,
    CALIBRATION_IMAGES = 2,
    CALIBRATION_MAX_PIXELS = 2560 * 1440,
    CALIBRATION_MAX_AXIS = 4096
};

typedef struct {
    const render_calibration_t *frame;
    renderer_t *renderer;
    calibration_report_t *report;
    uint8_t *reference;
    size_t bytes;
    uint64_t start_ns;
} calibration_run_t;

/* Run the default first, then warm both alternatives and counterbalance the timed pairs. */
static void calibration_run(calibration_run_t *run);

/* Draw and synchronously verify one trial. Stop on any invalid frame or timing. */
static bool calibration_trial(calibration_run_t *run, calibration_path_t path, size_t round);

calibration_path_t render_calibrate(renderer_t *renderer, const render_calibration_t *frame,
                                    calibration_report_t *report)
{
    if (report)
        *report = (calibration_report_t){0};
    if (!renderer)
        return CALIBRATION_DEFAULT;
    renderer->submission = CALIBRATION_DEFAULT;
    renderer->submission_used = false;
    if (!report || !renderer->line_vbo || !frame || !frame->draw ||
        frame->width_px <= 0 || frame->height_px <= 0 ||
        frame->width_px > CALIBRATION_MAX_AXIS || frame->height_px > CALIBRATION_MAX_AXIS ||
        frame->width_px > CALIBRATION_MAX_PIXELS / frame->height_px)
        return CALIBRATION_DEFAULT;
    calibration_run_t run = {
        .frame = frame, .renderer = renderer, .report = report,
        .bytes = (size_t)frame->width_px * (size_t)frame->height_px * CALIBRATION_RGBA,
        .start_ns = host_ticks_ns()
    };
    if (!run.start_ns || !render_device_is_ok())
        return CALIBRATION_DEFAULT;
    run.reference = malloc(CALIBRATION_IMAGES * run.bytes);
    if (!run.reference)
        return CALIBRATION_DEFAULT;
    calibration_run(&run);
    free(run.reference);
    renderer->submission = calibration_choose(report);
    renderer->submission_used = false;
    return renderer->submission;
}

static void calibration_run(calibration_run_t *run)
{
    static const calibration_path_t order[][CALIBRATION_PATHS] = {
        {CALIBRATION_DEFAULT, CALIBRATION_SINGLE_INSTANCE, CALIBRATION_REUSE_LINES},
        {CALIBRATION_DEFAULT, CALIBRATION_SINGLE_INSTANCE, CALIBRATION_REUSE_LINES},
        {CALIBRATION_REUSE_LINES, CALIBRATION_SINGLE_INSTANCE, CALIBRATION_DEFAULT},
        {CALIBRATION_SINGLE_INSTANCE, CALIBRATION_REUSE_LINES, CALIBRATION_DEFAULT},
        {CALIBRATION_DEFAULT, CALIBRATION_REUSE_LINES, CALIBRATION_SINGLE_INSTANCE},
        {CALIBRATION_REUSE_LINES, CALIBRATION_DEFAULT, CALIBRATION_SINGLE_INSTANCE},
        {CALIBRATION_SINGLE_INSTANCE, CALIBRATION_DEFAULT, CALIBRATION_REUSE_LINES}
    };
    _Static_assert(sizeof(order) / sizeof(order[0]) == 1 + CALIBRATION_ROUNDS, "trial order");
    assert(run && run->reference);
    for (size_t round = 0; round <= CALIBRATION_ROUNDS; round++) {
        for (size_t i = 0; i < CALIBRATION_PATHS; i++) {
            if (!calibration_trial(run, order[round][i], round))
                return;
        }
    }
}

static bool calibration_trial(calibration_run_t *run, calibration_path_t path, size_t round)
{
    assert(run && run->renderer && run->frame && run->report);
    const render_calibration_t *frame = run->frame;
    calibration_report_t *report = run->report;
    uint8_t *image = report->matched_frames ? run->reference + run->bytes : run->reference;
    run->renderer->submission = path;
    run->renderer->submission_used = false;
    uint64_t start = host_ticks_ns();
    if (start < run->start_ns + report->duration_ns)
        return false;
    report->duration_ns = start - run->start_ns;
    if (report->duration_ns >= CALIBRATION_BUDGET_NS)
        return false;
    bool drawn = frame->draw(frame->context) &&
                 render_read_rgba(image, frame->width_px, frame->height_px) == RENDER_OK;
    uint64_t end = host_ticks_ns();
    /* Coarse clocks can tie. Compare the image, but leave zero timings ineligible. */
    if (!render_device_is_ok() || !drawn || end < start)
        return false;
    if (image != run->reference && memcmp(run->reference, image, run->bytes) != 0)
        return false;
    uint64_t checked = host_ticks_ns();
    if (checked < end)
        return false;
    report->duration_ns = checked - run->start_ns;
    report->matched_frames++;
    if (round && (path == CALIBRATION_DEFAULT || run->renderer->submission_used))
        report->elapsed_ns[path][round - 1] = end - start;
    return report->duration_ns < CALIBRATION_BUDGET_NS;
}
