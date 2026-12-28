#ifndef NN_CLIENT_H
#define NN_CLIENT_H

#include "nn3d/delivery.h"
#include "nn3d/packet_codec.h"
#include "nn3d/server.h"

/* The client half of a server.h session. It owns connection setup, keepalives, receipts,
 * the byte budget and one reliable route. The game owns the endpoint and every payload. */
enum {
    CLIENT_RELIABLE = SERVER_DATA + 1,
    /* One full reliable piece beside the two keepalives that one second can hold. */
    CLIENT_MIN_BYTES_PER_S = PACKET_ROUTED_BYTES + 2 * SERVER_CONTROL_BYTES
};

typedef enum {
    CLIENT_OK = 0,
    CLIENT_EMPTY,          /* No complete reliable message. */
    CLIENT_IGNORED,        /* Stale, foreign, duplicate or malformed event. */
    CLIENT_LIMIT,          /* Over the byte budget, or dropped by local backpressure. */
    CLIENT_BUSY,           /* An earlier reliable message still has pieces to queue. */
    CLIENT_ENDED,          /* The session is over. client_phase gives the reason. */
    CLIENT_ERR_ARG = -1,
    CLIENT_ERR_STATE = -2, /* The session is not open. */
    CLIENT_ERR_TIME = -3,  /* The clock moved backwards. */
    CLIENT_ERR_SEND = -4   /* The endpoint refused a datagram. */
} client_status_t;

/* The phases after CLIENT_CLOSING are final. */
typedef enum {
    CLIENT_WAITING = 0, /* No transport connection yet. */
    CLIENT_CONNECTING,  /* Exchanging the handshake. */
    CLIENT_OPEN,
    CLIENT_CLOSING,     /* Sending disconnect notices. */
    CLIENT_CLOSED,      /* Ended by either side. */
    CLIENT_TIMED_OUT,   /* Nothing valid arrived for HANDSHAKE_TIMEOUT_MS. */
    CLIENT_LOST,        /* The transport disconnected. */
    CLIENT_FAILED       /* The reliable route failed. See delivery.fault. */
} client_phase_t;

typedef struct {
    net_t *net;             /* Borrowed until the session ends. */
    packet_identity_t game; /* Protocol and version, salt zero. */
    uint64_t nonce;         /* Unpredictable and nonzero. Use a fresh one per attempt. */
    uint8_t *storage;       /* Borrowed. Holds one incoming reliable message. */
    size_t capacity;        /* NULL and zero if the server sends none. */
    uint32_t transfer_ms;   /* See delivery_cfg_t. */
    uint32_t retry_ms;
    uint32_t bytes_per_s;   /* Outgoing budget, at least CLIENT_MIN_BYTES_PER_S. */
} client_cfg_t;

typedef struct {
    double loss;     /* Fraction of sent datagrams the server never received. */
    uint64_t rtt_ms; /* Latest round trip on SERVER_DATA. */
    uint64_t sent_bytes;
    uint64_t received_bytes;
} client_stats_t;

/* Caller-owned, single-threaded storage. Treat fields as read-only after init. */
typedef struct {
    net_t *net;
    packet_identity_t game;
    uint64_t nonce;
    uint64_t now_ms;
    handshake_t session;
    delivery_t delivery;
    packet_budget_t budget;
    packet_ack_t receipts;
    packet_loss_t loss;
    uint64_t sent_ms[PACKET_WINDOW];
    uint64_t rtt_ms;
    uint64_t sent_bytes;
    uint64_t received_bytes;
    uint16_t next;
    uint16_t sampled; /* Last send sequence used for rtt_ms. */
    bool has_sample;
    bool lost;
} client_t;

/* Prepare one session attempt. Bad settings return ERR_ARG without changing client. To
 * reconnect, open a new endpoint and call this again with a fresh nonce. No teardown. */
client_status_t client_init(client_t *client, const client_cfg_t *cfg);

/* Set the monotonic clock, then send due handshake, keepalive and reliable traffic within
 * the byte budget. Call once per tick, before draining net_poll into client_receive. Returns
 * ENDED once the session is over. */
client_status_t client_advance(client_t *client, uint64_t now_ms);

/* Feed one borrowed net_poll event. NET_CONNECTED starts the handshake. OK with a nonzero
 * out->size returns a new SERVER_DATA datagram, once, possibly out of order. Every other
 * result leaves out->size zero. */
client_status_t client_receive(client_t *client, packet_message_t *out, const net_event_t *event);

/* Send a nonempty payload of at most PACKET_PAYLOAD bytes on SERVER_DATA. It may be lost or
 * reordered. LIMIT sends nothing. Unfinished reliable traffic keeps room for one full piece,
 * so a small budget returns LIMIT more often until delivery_is_idle(&client->delivery). */
client_status_t client_send(client_t *client, delivery_payload_t payload);

/* Queue one reliable message on CLIENT_RELIABLE. It can wait for the session to open. Keep
 * the borrowed bytes unchanged until delivery_is_idle(&client->delivery). */
client_status_t client_queue(client_t *client, delivery_payload_t message);

/* Return the next complete reliable message, in order. It borrows cfg.storage until the
 * next call. Messages completed before the session ended can still be read. */
client_status_t client_take(client_t *client, delivery_payload_t *out);

/* Start an orderly close. Keep calling client_advance until it returns ENDED to send the
 * repeated notices. An unopened session closes at once. NULL is harmless. */
void client_disconnect(client_t *client);

/* The current phase. NULL gives CLIENT_WAITING. */
client_phase_t client_phase(const client_t *client);

/* Copy the traffic counters. NULL gives zeros. */
client_stats_t client_stats(const client_t *client);

#endif /* NN_CLIENT_H */
