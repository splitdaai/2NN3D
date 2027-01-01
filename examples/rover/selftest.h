#ifndef ROVER_SELFTEST_H
#define ROVER_SELFTEST_H

#include "rover.h"

typedef enum {
    SELFTEST_OK = 0,
    SELFTEST_ERR_ARG = -1,
    SELFTEST_ERR_RUN = -2,
    SELFTEST_ERR_MOTION = -3,
    SELFTEST_ERR_PICTURE = -4,
    SELFTEST_ERR_FILE = -5
} selftest_status_t;

/* Checks forward travel with the chase camera behind the truck, pushing
 * the crate, steering, wheel rotation and braking. A drawn frame
 * shows sky above ground, and a few real presented frames run cleanly. A low preset
 * compares its draw count to high. frame_path, when not NULL, receives
 * the drawn frame as a PPM.
 * Prints each measurement on stderr.
 * Fails with SELFTEST_ERR_ARG on a NULL rover, SELFTEST_ERR_RUN when a
 * step or draw fails, SELFTEST_ERR_MOTION or SELFTEST_ERR_PICTURE when a
 * check fails, SELFTEST_ERR_FILE when the PPM cannot be written. */
selftest_status_t selftest_run(rover_t *rover, const char *frame_path);

/* Exercise a live two-truck session. A missing convoy gives SELFTEST_ERR_ARG.
 * Report failed steps and draws as SELFTEST_ERR_RUN or bad motion as SELFTEST_ERR_MOTION. */
selftest_status_t selftest_convoy(rover_t *rover);

/* Drive two quality reductions and compare the real draw counts at a fixed pose. */
selftest_status_t selftest_adaptive_quality(rover_t *rover);

/* Check the HUD, sky and ground in the drawn back buffer and present it.
 * A non-NULL frame_path saves the checked frame as a PPM before the swap.
 * Returns the same argument, capture, picture and file errors as selftest_run. */
selftest_status_t selftest_picture(rover_t *rover, const char *frame_path);

#endif /* ROVER_SELFTEST_H */
