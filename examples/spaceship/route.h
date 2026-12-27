#ifndef SPACESHIP_ROUTE_H
#define SPACESHIP_ROUTE_H

#include "nn3d/gate.h"

enum { SPACESHIP_GATE_COUNT = 6 };
#define SPACESHIP_GATE_RADIUS_M 9.0f

typedef struct {
    gate_t records[SPACESHIP_GATE_COUNT];
    gate_course_t course;
} spaceship_route_t;

/* Read the six oriented rings. Keep this owner at a stable address after loading. */
gate_status_t spaceship_route_load(spaceship_route_t *route, size_t *line, const char *path);

#endif
