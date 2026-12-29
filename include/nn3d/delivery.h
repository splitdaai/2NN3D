#ifndef NN_DELIVERY_H
#define NN_DELIVERY_H

#include "nn3d/fragment.h"
#include "nn3d/net.h"

typedef enum {
    DELIVERY_OK = 0,
    DELIVERY_EMPTY,            /* No frame is due, or no message is complete. */
    DELIVERY_BUSY,             /* An earlier message still has pieces to queue. */
    DELIVERY_IGNORED,          /* Not a valid frame for this route and session. */
    DELIVERY_ERR_ARG = -1,
    DELIVERY_ERR_TIMEOUT = -2, /* An incoming message did not finish within transfer_ms. */
    DELIVERY_ERR_SPACE = -3,   /* An incoming message is larger than the storage. */
    DELIVERY_ERR_FORMAT = -4,  /* The peer sent malformed or conflicting pieces. */
    DELIVERY_ERR_SEND = -5     /* An attached server route lost its transport. */
} delivery_status_t;

typedef struct {
    uint8_t *storage;     /* Borrowed until reinitialized. Holds one incoming message. */
    size_t capacity;      /* 1 through FRAGMENT_MAX_BYTES. NULL and zero for send only. */
    uint32_t transfer_ms; /* Positive limit from the first piece to the last. */
    uint32_t retry_ms;    /* Positive delay before an unacknowledged piece is resent. */
    uint8_t route;        /* Agreed nonzero route byte, distinct from SERVER_DATA. */
} delivery_cfg_t;

/* The negotiated identity and the caller's monotonic clock. */
typedef struct {
    packet_identity_t identity;
    uint64_t now_ms;
} delivery_session_t;

typedef struct {
    const uint8_t *bytes;
    size_t size;
} delivery_payload_t;

/* One complete routed datagram for net_send. */
typedef struct {
    uint8_t bytes[PACKET_ROUTED_BYTES];
    size_t size;
} delivery_frame_t;

/* Caller-owned, single-threaded storage for one end of one reliable route. Each end can
 * send and receive ordered messages of up to FRAGMENT_MAX_BYTES. Read-only after init. */
typedef struct {
    packet_tx_t tx;
    packet_rx_t rx;
    fragment_tx_t outgoing;
    fragment_rx_t incoming;
    uint32_t retry_ms;
    uint16_t next_id;
    uint8_t route;
    bool queueing;
    bool reply;
    delivery_status_t fault; /* The first error on the route. It ends the route. */
} delivery_t;

/* Start a fresh route. Both ends must start together, once per session. Bad settings
 * return ERR_ARG without changing delivery. No allocation or teardown. */
delivery_status_t delivery_init(delivery_t *delivery, delivery_cfg_t cfg);

/* Queue one nonempty message, before or after the session opens. Keep the borrowed bytes
 * unchanged until delivery_is_idle. BUSY means retry after more of the last message is
 * acknowledged. */
delivery_status_t delivery_send(delivery_t *delivery, delivery_payload_t message);

/* Write the next due piece, retry or acknowledgement. Call each tick once the session is
 * open, and again until EMPTY or the byte budget is spent. A frame that is not sent, or is
 * lost, goes out again after retry_ms. A route error is returned on every later call. */
delivery_status_t delivery_write(delivery_t *delivery, delivery_frame_t *out,
                                 delivery_session_t session);

/* Apply one datagram received on this route. IGNORED leaves the route unchanged. Pieces
 * beyond the window are not acknowledged, so the peer sends them again. */
delivery_status_t delivery_read(delivery_t *delivery, const net_event_t *event,
                                delivery_session_t session);

/* Return the next complete message, in the order sent. It borrows the configured storage
 * until the next call. Call until EMPTY each tick. Unread messages hold back the peer. */
delivery_status_t delivery_take(delivery_t *delivery, delivery_payload_t *out, uint64_t now_ms);

/* True once the peer has acknowledged every queued message. */
bool delivery_is_idle(const delivery_t *delivery);

#endif /* NN_DELIVERY_H */
