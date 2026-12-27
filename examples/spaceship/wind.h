#ifndef SPACESHIP_WIND_H
#define SPACESHIP_WIND_H

#include "nn3d/windsock.h"
#include "pilot.h"

enum { WINDSOCK_BANDS = 3 };

extern const windsock_cfg_t SHIP_CLOTH;

/* Apply apparent wind at the hull mount for one fixed step. */
bool spaceship_wind(windsock_t *wind, const flight_state_t *state, float dt_s);

#endif
