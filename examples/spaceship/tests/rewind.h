#ifndef SPACESHIP_REWIND_H
#define SPACESHIP_REWIND_H

#include "pilot.h"

/* Replay delayed flight commands, then return the corrected pose for the rendered check. */
bool spaceship_test_rewind(const gate_course_t *gates, spaceship_pilot_t *result);

#endif
