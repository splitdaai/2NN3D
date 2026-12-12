#ifndef ROVER_CONVOY_LINK_H
#define ROVER_CONVOY_LINK_H

#include "nn3d/fragment.h"
#include "nn3d/packet_codec.h"
#include "nn3d/server.h"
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
    net_peer_t host_peer;
    handshake_t session;
    packet_identity_t identity;
    packet_tx_t guide;
    packet_rx_t received;
    fragment_rx_t fragments;
    uint8_t storage[CONVOY_GUIDE_BYTES];
    vec3_t directions[CONVOY_POINTS];
    quat_t rotations[CONVOY_POINTS];
    bool ready;
    packet_ack_t snapshots;
    packet_loss_t loss;
    packet_budget_t budget;
    uint16_t next;
    uint64_t sent[PACKET_WINDOW];
    uint64_t now_ms;
    uint64_t rtt_ms;
    size_t bytes;
    size_t bytes_per_s;
} convoy_link_t;

/* Build an isolated, lossy in-process connection. Always deinit on failure. */
rover_status_t convoy_link_init(convoy_link_t *link, uint32_t seed);

/* Destroy any endpoints acquired during init. */
void convoy_link_deinit(convoy_link_t *link);

/* Pump one tick of control traffic and reliable retransmission. */
rover_status_t convoy_link_advance(convoy_link_t *link, uint64_t now_ms);

/* Feed one host event into the appropriate route. Borrow the game context for the session. */
rover_status_t convoy_link_host(convoy_link_t *link, server_t *server, void *context,
                                const net_event_t *event);

/* Return one decoded snapshot, or an empty message for control traffic. */
rover_status_t convoy_link_read(convoy_link_t *link, packet_message_t *out,
                                const net_event_t *event);

/* Frame a prediction batch and charge the complete wire size. */
rover_status_t convoy_link_send(convoy_link_t *link, packet_message_t *message);

#endif
