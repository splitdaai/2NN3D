#ifndef SPACESHIP_MULTIPLAYER_LINK_H
#define SPACESHIP_MULTIPLAYER_LINK_H

#include "nn3d/client.h"
#include "nn3d/packet_codec.h"
#include "nn3d/server.h"

typedef enum {
    LINK_OK = 0,
    LINK_ERR_ARG,
    LINK_ERR_BOOT,
    LINK_ERR_STEP
} link_status_t;

enum {
    FLIGHT_CLIENT,
    FLIGHT_HOST,
    FLIGHT_ENDS,
    FLIGHT_POINTS = 48,
    FLIGHT_GUIDE_BYTES = FLIGHT_POINTS * (PACKET_UNIT_VECTOR_BITS + PACKET_QUATERNION_BITS)
                       / PACKET_BYTE_BITS
};

/* One private link per pilot. The host sends a reliable flight guide before
 * launch. The wingman uses the decoded samples to modulate its throttle. */
typedef struct {
    net_t *ends[FLIGHT_ENDS];
    client_t client;
    packet_identity_t game;
    delivery_t guide;
    uint8_t outgoing[FLIGHT_GUIDE_BYTES];
    uint8_t storage[FLIGHT_GUIDE_BYTES];
    vec3_t directions[FLIGHT_POINTS];
    bool ready;
    uint64_t now_ms;
} flight_link_t;

/* Build an isolated, lossy in-process connection. Always deinit on failure. */
link_status_t flight_link_init(flight_link_t *link, uint32_t seed);

/* Destroy any endpoints acquired during init. */
void flight_link_deinit(flight_link_t *link);

/* Pump one tick of control traffic and reliable retransmission. */
link_status_t flight_link_advance(flight_link_t *link, uint64_t now_ms);

/* Attach the reliable route and queue the guide on SERVER_JOIN. */
link_status_t flight_link_queue(flight_link_t *link, server_t *server, nn_ref_t ref);

/* Feed one host event into the appropriate route. Borrow the game context for the session. */
link_status_t flight_link_host(flight_link_t *link, server_t *server, void *context,
                                const net_event_t *event);

/* Return one decoded snapshot, or an empty message for control traffic. */
link_status_t flight_link_read(flight_link_t *link, packet_message_t *out,
                                const net_event_t *event);

/* Frame a prediction batch and charge the complete wire size. */
link_status_t flight_link_send(flight_link_t *link, packet_message_t *message);

#endif
