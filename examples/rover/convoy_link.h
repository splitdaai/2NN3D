#ifndef ROVER_CONVOY_LINK_H
#define ROVER_CONVOY_LINK_H

#include "nn3d/client.h"
#include "rover.h"

enum {
    CONVOY_CLIENT,
    CONVOY_HOST,
    CONVOY_ENDS,
    CONVOY_POINTS = 48,
    CONVOY_GUIDE_BYTES = CONVOY_POINTS * (PACKET_UNIT_VECTOR_BITS + PACKET_QUATERNION_BITS)
                       / PACKET_BYTE_BITS
};

/* The steering guide and the signed yaw codec share one half-turn in radians. */
extern const float CONVOY_PI;

/* One private link per driver. The host sends a reliable steering guide before
 * play. The client uses its decoded heading samples while on autopilot. */
typedef struct {
    net_t *ends[CONVOY_ENDS];
    client_t client;
    packet_identity_t game;
    delivery_t guide;           /* The host's end of the reliable route. */
    uint8_t outgoing[CONVOY_GUIDE_BYTES];
    uint8_t storage[CONVOY_GUIDE_BYTES];
    vec3_t directions[CONVOY_POINTS];
    quat_t rotations[CONVOY_POINTS];
    bool ready;
    uint64_t now_ms;
    uint64_t measured;
    size_t bytes_per_s;
} convoy_link_t;

/* Build an isolated, lossy in-process connection. Set game to the game's protocol and
 * version first. Always deinit on failure. */
rover_status_t convoy_link_init(convoy_link_t *link, uint32_t seed);

/* Destroy any endpoints acquired during init. */
void convoy_link_deinit(convoy_link_t *link);

/* Advance the simulated link and the client session by one tick. */
rover_status_t convoy_link_advance(convoy_link_t *link, uint64_t now_ms);

/* Decode the guide once it has arrived. Call after draining the client endpoint. */
rover_status_t convoy_link_update(convoy_link_t *link);

/* Refresh the traffic rate. Call once per second. */
void convoy_link_measure(convoy_link_t *link);

/* Attach the reliable route and queue the guide on SERVER_JOIN. */
rover_status_t convoy_link_queue(convoy_link_t *link, server_t *server, nn_ref_t ref);

/* Feed one host event into the appropriate route. Borrow the game context for the session. */
rover_status_t convoy_link_host(convoy_link_t *link, server_t *server, void *context,
                                const net_event_t *event);

/* Return one decoded snapshot, or an empty message for control traffic. */
rover_status_t convoy_link_read(convoy_link_t *link, packet_message_t *out,
                                const net_event_t *event);

/* Send one prediction batch within the client's byte budget. */
rover_status_t convoy_link_send(convoy_link_t *link, const packet_message_t *message);

#endif
