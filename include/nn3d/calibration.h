#ifndef NN_CALIBRATION_H
#define NN_CALIBRATION_H

#include <stdint.h>

/* Each candidate differs from the default in just one submission operation. */
typedef enum {
    CALIBRATION_DEFAULT = 0,
    CALIBRATION_SINGLE_INSTANCE,
    CALIBRATION_REUSE_LINES,
    CALIBRATION_PATHS
} calibration_path_t;

enum {
    CALIBRATION_ROUNDS = 6,
    CALIBRATION_FRAMES = (1 + CALIBRATION_ROUNDS) * CALIBRATION_PATHS,
    CALIBRATION_BUDGET_NS = 250000000
};

/* The reference counts as the first matching frame. The warmup for each path
 * counts towards matched_frames and duration_ns but has no timing entry.
 * Zero marks an unusable sample, including an unexercised submission path. */
typedef struct {
    uint64_t elapsed_ns[CALIBRATION_PATHS][CALIBRATION_ROUNDS];
    uint64_t duration_ns;
    unsigned matched_frames;
} calibration_report_t;

/* Require identical images, a complete run within budget and a clear win in
 * every paired round. NULL, uncertain and incomplete results keep the default. */
calibration_path_t calibration_choose(const calibration_report_t *report);

#endif /* NN_CALIBRATION_H */
