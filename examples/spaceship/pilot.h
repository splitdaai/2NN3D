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

typedef enum {
    PILOT_OK = 0,
    PILOT_ERR_ARG,
    PILOT_ERR_CONFIG,
    PILOT_ERR_COMMAND,
    PILOT_ERR_STEP,
    PILOT_ERR_GATES
} pilot_status_t;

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

/* Latch mapped input once per frame. Reject NULL arguments or invalid commands. */
pilot_status_t spaceship_latch(flight_t *flight, const input_t *input, float frame_s);

/* Advance the borrowed pilot by one tick. Require all pointers.
 * Report flight integration and gate failures separately. */
pilot_status_t spaceship_tick(spaceship_pilot_t *pilot, flight_t *flight,
                              const gate_course_t *course, float step_s);

/* Replay a command on a borrowed pilot. Require a course and a pilot.
 * Report controller setup, latch or tick errors. */
pilot_status_t spaceship_replay(spaceship_pilot_t *pilot, flight_command_t command,
                                const gate_course_t *course, float step_s);

#endif
