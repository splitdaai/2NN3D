#ifndef SPACESHIP_MULTIPLAYER_H
#define SPACESHIP_MULTIPLAYER_H

#include "pilot.h"

/* Fly both seats over lossy loopback. Return the final predicted and remote
 * pilots for the caller's render check only after the simulation passes. */
bool spaceship_test_multiplayer(const gate_course_t *gates, spaceship_pilot_t *local,
                                spaceship_pilot_t *remote);

#endif
