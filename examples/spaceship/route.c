/* Load the flight gates into the route's own fixed storage. */

#include "route.h"

gate_status_t spaceship_route_load(spaceship_route_t *route, size_t *line, const char *path)
{
    if (!route)
        return GATE_ERR_ARG;
    gate_course_t course = {
        .gates = route->records, .capacity = SPACESHIP_GATE_COUNT,
        .expected = SPACESHIP_GATE_COUNT, .radius_m = SPACESHIP_GATE_RADIUS_M
    };
    gate_status_t status = gate_read_file(&course, line, path);
    if (status == GATE_OK)
        route->course = course;
    return status;
}
