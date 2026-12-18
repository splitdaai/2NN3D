#ifndef NN_CONTROL_INTERNAL_H
#define NN_CONTROL_INTERNAL_H

#include "nn3d/control.h"

/* Require a live, dynamic, non-trigger body bound to the active TRS root. */
bool control_has_dynamic_root(const control_t *control);

/* Sample the configured vehicle axes and retain taps until the next step. */
control_status_t control_vehicle_latch(control_t *control);

/* Consume one latched command on an attached, validated target. */
control_status_t control_vehicle_step(control_t *control, float dt_s);

#endif /* NN_CONTROL_INTERNAL_H */
