#ifndef ROVER_ROLLBACK_H
#define ROVER_ROLLBACK_H

#include "rover.h"

typedef struct rollback rollback_t;

/* Borrow a freshly booted solo rover for the scripted run. */
rover_status_t rollback_create(rollback_t **out, rover_t *rover);

/* Release only the private playback state. Safe on NULL. */
void rollback_destroy(rollback_t *run);

/* Draw into the back buffer. The caller presents the frame. In a self-test,
 * go straight to the first correction and
 * check that the two probe results differ on the supplied course. */
rover_status_t rollback_frame(rollback_t *run, bool self_test);

#endif /* ROVER_ROLLBACK_H */
