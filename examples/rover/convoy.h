#ifndef ROVER_CONVOY_H
#define ROVER_CONVOY_H

#include "rover.h"

typedef struct convoy convoy_t;

/* Create a two-driver session on the borrowed demo scene. Destroy before demo teardown.
 * On failure leave out NULL. The caller discards the scene on setup failure. */
rover_status_t convoy_create(convoy_t **out, demo_t *demo, float step_s);

/* Release both simulated links. NULL is safe. */
void convoy_destroy(convoy_t *convoy);

/* Advance both clients by one fixed interval. Report protocol errors as step failures. */
rover_status_t convoy_step(convoy_t *convoy);

/* Latch reset or driver changes from the borrowed frame input. NULL is harmless. */
void convoy_latch(convoy_t *convoy, const input_t *in);

/* Draw measured link and prediction counters using the borrowed renderer. */
rover_status_t convoy_draw(const convoy_t *convoy, renderer_t *renderer, hud_view_t view);

/* True once both clients have received one another's snapshots. */
bool convoy_is_live(const convoy_t *convoy);

/* Borrow the other truck's rig for the life of the session. NULL until first placement. */
const wheel_rig_t *convoy_remote_rig(const convoy_t *convoy);

#endif
