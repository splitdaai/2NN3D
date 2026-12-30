#ifndef SPACESHIP_PILOT_H
#define SPACESHIP_PILOT_H

#include "nn3d/flight.h"
#include "nn3d/timestep.h"
#include "route.h"

enum {
    SPACESHIP_PILOT_HZ = 120,
    SHIP_RESET = 0, SHIP_CAMERA, SHIP_GUST, SHIP_FILTER, SHIP_QUIT,
    SHIP_TURN, SHIP_TILT, SHIP_LIFT, SHIP_THRUST, SHIP_BRAKE, SHIP_BOOST,
    SHIP_LOOK_X, SHIP_LOOK_Y, SHIP_STICK_X, SHIP_STICK_Y, SHIP_STICK_POWER, SHIP_SEAT,
    SHIP_RELOAD, SHIP_INSPECT, SHIP_PREVIOUS, SHIP_NEXT
};

extern const input_map_t SHIP_MAP;
extern const flight_cfg_t SHIP_FLIGHT;
extern const timestep_cfg_t SHIP_CLOCK;

/* Only the pose and progress need to fit in a prediction checkpoint. */
typedef struct {
    flight_state_t state;
    gate_run_t run;
    bool wide;
} spaceship_pilot_t;

/* Set up the launch pose and chase preset. */
void spaceship_pilot_reset(spaceship_pilot_t *pilot);

/* Latch mapped controls once before running this frame's fixed steps. */
bool spaceship_latch(flight_t *flight, const input_t *input, float frame_s);

/* Advance one fixed tick and test its path against the configured gates. */
bool spaceship_tick(spaceship_pilot_t *pilot, flight_t *flight, const gate_course_t *course,
                    float step_s);

/* Recreate one prediction tick from a compact checkpoint and an explicit command. */
bool spaceship_replay(spaceship_pilot_t *pilot, flight_command_t command,
                      const gate_course_t *course, float step_s);

#endif
