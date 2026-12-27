/* Load the actual flight course and fly through its first ring. */
#include <stdio.h>

#include "route.h"

int main(int argc, char **argv)
{
    spaceship_route_t route = {0};
    size_t line = 0;
    if (argc != 3 || spaceship_route_load(&route, &line, argv[2]) != GATE_OK ||
        line || route.course.count != SPACESHIP_GATE_COUNT || route.course.gates != route.records)
        return 1;
    gate_run_t run = {0};
    gate_move_t launch = {.from = {0, 60, 0}, .to = {0, 60, -100}, .dt_s = 1};
    if (gate_advance(&route.course, &run, launch) != GATE_OK || run.next != 1 ||
        run.gate_s < 0.619 || run.gate_s > 0.621)
        return 1;
    FILE *bad = fopen(argv[1], "wb");
    if (!bad)
        return 1;
    int written = fputs("gate 1 2 3 0 0 -1\nbroken\n", bad);
    if (fclose(bad) || written < 0)
        return 1;
    gate_status_t status = spaceship_route_load(&route, &line, argv[1]);
    return status != GATE_OK && line == 2 && route.records[0].center.z == -62 &&
           route.records[SPACESHIP_GATE_COUNT - 1].center.z == -648 ? 0 : 1;
}
