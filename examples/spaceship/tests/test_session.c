/* Exercise both network scenarios without a renderer, including in the Node build. */
#include "multiplayer.h"
#include "rewind.h"

int main(int argc, char **argv)
{
    spaceship_route_t route = {0};
    spaceship_pilot_t local;
    spaceship_pilot_t remote;
    if (argc != 2 || spaceship_route_load(&route, NULL, argv[1]) != GATE_OK)
        return 1;
    if (!spaceship_test_multiplayer(&route.course, &local, &remote))
        return 1;
    return spaceship_test_rewind(&route.course, &local) ? 0 : 1;
}
