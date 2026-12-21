#ifndef SPACESHIP_ROUTE_H
#define SPACESHIP_ROUTE_H

#include "pilot.h"

typedef struct {
    vec3_t gates[SPACESHIP_GATE_COUNT];
} spaceship_route_t;

typedef enum {
    ROUTE_OK = 0,
    ROUTE_ERR_ARG,
    ROUTE_ERR_IO,
    ROUTE_ERR_RECORD,
    ROUTE_ERR_FIELDS,
    ROUTE_ERR_LIMIT,
    ROUTE_ERR_INCOMPLETE
} spaceship_route_status_t;

/* Read a complete route or leave out unchanged. Errors identify the offending physical
 * line, the next line when gates are missing, or zero on an open failure. */
spaceship_route_status_t spaceship_route_load(spaceship_route_t *out, size_t *line,
                                              const char *path);

/* Return a static description of the loader result. */
const char *spaceship_route_message(spaceship_route_status_t status);

#endif
