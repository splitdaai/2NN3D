#ifndef NN_SERVER_H
#define NN_SERVER_H

#include "nn3d/delivery.h"
#include "nn3d/handshake.h"
#include "nn3d/id.h"
#include "nn3d/timestep.h"

enum {
    SERVER_DATA = 1,
    CLIENT_RELIABLE = SERVER_DATA + 1,
    SERVER_CONTROL_BYTES = PACKET_ROUTE_BYTES + HANDSHAKE_BYTES,
    SERVER_CARRIERS = 2,
    SERVER_PENDING = SERVER_CARRIERS * NET_MAX_PEERS
};

typedef enum {
    SERVER_OK = 0,
    SERVER_LIMIT,
    SERVER_FULL,
    SERVER_IGNORED,
    SERVER_ERR_ARG = -1,
    SERVER_ERR_PEER = -2,
    SERVER_ERR_GENERATION = -3,
    SERVER_ERR_SEND = -4,
    SERVER_ERR_POLL = -5,
    SERVER_ERR_CLOCK = -6,
    SERVER_ERR_SLEEP = -7,
    SERVER_ERR_SETUP = -8,
    SERVER_ERR_DELIVERY = -9
} server_status_t;

typedef enum {
    SERVER_JOIN,
    SERVER_MESSAGE,
    SERVER_LEAVE,
    SERVER_TICK
} server_kind_t;

/* The endpoint and optional game data remain borrowed until removal. */
typedef struct {
    net_t *endpoint;
    size_t room;
    void *data;
} server_source_t;

typedef struct {
    const uint8_t *bytes;
    size_t size;
} server_payload_t;

typedef struct {
    nn_ref_t ref;
    server_source_t source;
    net_peer_t peer;
    packet_identity_t identity;
} server_client_t;

typedef struct {
    server_kind_t kind;
    uint64_t tick;
    server_client_t client; /* Snapshot except on SERVER_TICK. */
    bool timed_out;         /* SERVER_LEAVE only. */
    const uint8_t *bytes;   /* SERVER_MESSAGE only, borrowed during the callback. */
    size_t size;
} server_event_t;

/* Supply a static const table. Callbacks may resolve or send but must never advance
 * or reinitialize the server. Only SERVER_TICK may kick a client synchronously.
 * Optional poll_tick feeds server_receive after budget renewal, before expiry. */
typedef struct {
    void (*event)(void *context, const server_event_t *event);
    server_status_t (*poll_tick)(void *context);
} server_hooks_t;

typedef struct {
    timestep_cfg_t timestep;
    handshake_server_t admission; /* Required cookie function. See handshake.h. */
    size_t capacity; /* 1 through NET_MAX_PEERS */
    size_t messages_per_client;
    size_t messages_per_tick;
    uint64_t idle_ticks; /* Zero disables game inactivity expiry, not handshake timeout. */
    const server_hooks_t *hooks;
    void *context;
} server_cfg_t;

typedef struct {
    server_client_t client;
    handshake_t session;
    delivery_t *delivery;
    packet_ack_t receipts;
    uint16_t next;
    uint64_t last_message;
    size_t messages;
} server_slot_t;

/* Only transport metadata is retained before admission. No challenge state. */
typedef struct {
    server_source_t source;
    net_peer_t peer;
    uint64_t started_ms;
} server_pending_t;

/* Caller-owned, single-threaded storage. Treat fields as read-only after init. */
typedef struct {
    server_cfg_t cfg;
    timestep_t clock;
    double elapsed_ms;
    uint64_t tick;
    uint64_t overruns;
    float worst_frame_s;
    size_t messages;
    server_slot_t slots[NET_MAX_PEERS];
    server_pending_t pending[SERVER_PENDING];
} server_t;

/* Initialize caller storage. Bad settings return ERR_ARG. Reinitializing invalidates
 * all references without emitting leave events. The caller owns endpoints. */
server_status_t server_init(server_t *server, server_cfg_t cfg);

/* Feed elapsed monotonic seconds, including time dropped by the simulation clamp.
 * Each fixed step renews budgets, polls, expires idle sessions, sends at most one due
 * reliable frame per attached client, then emits SERVER_TICK.
 * Keep one input_t per player. Feed validated messages through input_script_axis
 * and input_script_press. On SERVER_TICK run control_drive per player followed by
 * physics_step per world using timestep.step_s. Use separate servers for independent
 * clocks. Poll errors abort the frame. */
server_status_t server_advance(server_t *server, float elapsed_s);

/* Feed a borrowed net_poll event. NET_CONNECTED reserves only transport metadata
 * (room and data are captured here). Route zero carries handshake_message. Only
 * a validated response admits a player. SERVER_FULL leaves refusal to the caller.
 * SERVER_DATA carries one packet_frame with the negotiated identity. Deliver new
 * nonempty packets once within the receipt window, including reordered packets.
 * Invalid, stale and duplicate data packets are ignored. Valid CLIENT_RELIABLE frames
 * share the message budgets, including retries and acknowledgements. Only game data
 * refreshes idle_ticks. SERVER_LIMIT drops a message
 * without refreshing idle time. Reserve capacity times messages_per_client in
 * messages_per_tick for full allowances. Bound polling separately. */
server_status_t server_receive(server_t *server, server_source_t source, const net_event_t *event);

/* Call once on SERVER_JOIN to initialize a CLIENT_RELIABLE route. The server borrows
 * dedicated caller storage until SERVER_LEAVE. Queue with delivery_send and drain with
 * delivery_take using (uint64_t)server->elapsed_ms. A full send queue loses a frame.
 * Other send failures and transfer faults stay on this route. Check delivery->fault
 * or delivery_take on SERVER_TICK and decide whether to kick the player. server_receive
 * reports ERR_DELIVERY on a failed route. server_advance continues serving every player. */
server_status_t server_attach_delivery(server_t *server, nn_ref_t ref, delivery_t *delivery,
                                        delivery_cfg_t cfg);

/* Copy a live session to out. Stale or foreign handles return ERR_PEER. */
server_status_t server_resolve(const server_t *server, server_client_t *out, nn_ref_t ref);

/* Forget a session, emitting SERVER_LEAVE once. The caller owns the transport. */
server_status_t server_leave(server_t *server, nn_ref_t ref);

/* Send a borrowed, nonempty payload of at most PACKET_PAYLOAD bytes on SERVER_DATA.
 * Returns ERR_PEER for stale handles or ERR_SEND for local delivery failure. */
server_status_t server_send(server_t *server, nn_ref_t ref, server_payload_t payload);

/* Send a borrowed reason before removal. Failed notification still removes the
 * session. As with net_send, enqueue success does not guarantee receipt. */
server_status_t server_kick(server_t *server, nn_ref_t ref, server_payload_t reason);

/* Attempt every recipient in room using server_send. Write successes to out_sent.
 * Return ERR_SEND if any send failed. */
server_status_t server_broadcast(server_t *server, size_t *out_sent, size_t room,
                                 server_payload_t payload);

#endif /* NN_SERVER_H */
