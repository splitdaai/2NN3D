/* delivery.c: ordered messages over one acknowledged, fragmented route. */

#include <assert.h>

#include "nn3d/delivery.h"

/* Record the first route error and return it. */
static delivery_status_t delivery_fail(delivery_t *delivery, delivery_status_t status);
/* Copy pieces of the current message into free window slots. */
static void delivery_fill(delivery_t *delivery);
/* Latch a transfer that ran past its limit. */
static delivery_status_t delivery_check(delivery_t *delivery, uint64_t now_ms);
/* Frame one piece, or an acknowledgement when the message is empty. */
static delivery_status_t delivery_frame(delivery_t *delivery, delivery_frame_t *out,
                                        packet_message_t *message, packet_identity_t identity);

delivery_status_t delivery_init(delivery_t *delivery, delivery_cfg_t cfg)
{
    bool sender = !cfg.storage && !cfg.capacity;
    if (!delivery || !cfg.retry_ms || !cfg.transfer_ms || cfg.route == PACKET_CONTROL)
        return DELIVERY_ERR_ARG;
    fragment_rx_t incoming = {0};
    if (!sender && fragment_init(&incoming, cfg.storage, cfg.capacity,
                                 cfg.transfer_ms) != FRAGMENT_OK)
        return DELIVERY_ERR_ARG;
    *delivery = (delivery_t){
        .incoming = incoming, .retry_ms = cfg.retry_ms, .route = cfg.route
    };
    return DELIVERY_OK;
}

delivery_status_t delivery_send(delivery_t *delivery, delivery_payload_t message)
{
    if (!delivery || !delivery->retry_ms)
        return DELIVERY_ERR_ARG;
    if (delivery->fault != DELIVERY_OK)
        return delivery->fault;
    if (delivery->queueing)
        return DELIVERY_BUSY;
    fragment_status_t status = fragment_tx_init(&delivery->outgoing, delivery->next_id,
                                                message.bytes, message.size);
    if (status != FRAGMENT_OK)
        return DELIVERY_ERR_ARG;
    delivery->next_id++;
    delivery->queueing = true;
    delivery_fill(delivery);
    return DELIVERY_OK;
}

delivery_status_t delivery_write(delivery_t *delivery, delivery_frame_t *out,
                                 delivery_session_t session)
{
    if (!delivery || !out || !delivery->retry_ms)
        return DELIVERY_ERR_ARG;
    delivery_status_t status = delivery_check(delivery, session.now_ms);
    if (status != DELIVERY_OK)
        return status;
    delivery_fill(delivery);
    packet_message_t message = {0};
    bool due = packet_due(&delivery->tx, &message, session.now_ms, delivery->retry_ms);
    if (!due && !delivery->reply)
        return DELIVERY_EMPTY;
    return delivery_frame(delivery, out, &message, session.identity);
}

delivery_status_t delivery_read(delivery_t *delivery, const net_event_t *event,
                                delivery_session_t session)
{
    if (!delivery || !event || !delivery->retry_ms)
        return DELIVERY_ERR_ARG;
    if (delivery->fault != DELIVERY_OK)
        return delivery->fault;
    if (event->kind != NET_DATAGRAM || event->size <= PACKET_ROUTE_BYTES ||
        event->size > PACKET_ROUTED_BYTES || event->bytes[0] != delivery->route)
        return DELIVERY_IGNORED;
    packet_stream_t reader = packet_reader(event->bytes + PACKET_ROUTE_BYTES,
                                           event->size - PACKET_ROUTE_BYTES);
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    packet_status_t decoded = packet_frame(&reader, &message, &ack, session.identity);
    if (decoded != PACKET_OK)
        return DELIVERY_IGNORED;
    (void)packet_confirm(&delivery->tx, &ack, session.now_ms);
    if (message.size) {
        /* Answer duplicates too, because the first acknowledgement may have been lost. */
        (void)packet_accept(&delivery->rx, &message);
        delivery->reply = true;
    }
    return DELIVERY_OK;
}

delivery_status_t delivery_take(delivery_t *delivery, delivery_payload_t *out, uint64_t now_ms)
{
    if (!delivery || !out || !delivery->retry_ms)
        return DELIVERY_ERR_ARG;
    delivery_status_t status = delivery_check(delivery, now_ms);
    if (status != DELIVERY_OK)
        return status;
    packet_message_t piece = {0};
    while (packet_pop(&delivery->rx, &piece)) {
        fragment_rx_t *incoming = &delivery->incoming;
        if (!incoming->data)
            return delivery_fail(delivery, DELIVERY_ERR_SPACE);
        fragment_status_t received = fragment_receive(incoming, piece.data, piece.size, now_ms);
        if (received == FRAGMENT_COMPLETE) {
            *out = (delivery_payload_t){.bytes = incoming->data, .size = incoming->size};
            return DELIVERY_OK;
        }
        if (received == FRAGMENT_FULL)
            return delivery_fail(delivery, DELIVERY_ERR_SPACE);
        /* Pieces arrive once and in order, so anything else is a broken peer. */
        if (received != FRAGMENT_OK)
            return delivery_fail(delivery, DELIVERY_ERR_FORMAT);
    }
    return DELIVERY_EMPTY;
}

bool delivery_is_idle(const delivery_t *delivery)
{
    return delivery && !delivery->queueing && delivery->tx.first == delivery->tx.next;
}

static delivery_status_t delivery_fail(delivery_t *delivery, delivery_status_t status)
{
    assert(delivery && status < DELIVERY_OK);
    if (delivery->fault == DELIVERY_OK)
        delivery->fault = status;
    return delivery->fault;
}

static void delivery_fill(delivery_t *delivery)
{
    assert(delivery);
    while (delivery->queueing) {
        fragment_status_t status = fragment_enqueue(&delivery->outgoing, &delivery->tx);
        if (status == FRAGMENT_FULL)
            return;
        assert(status == FRAGMENT_OK || status == FRAGMENT_COMPLETE);
        delivery->queueing = status == FRAGMENT_OK;
    }
}

static delivery_status_t delivery_check(delivery_t *delivery, uint64_t now_ms)
{
    assert(delivery);
    if (delivery->fault != DELIVERY_OK)
        return delivery->fault;
    bool expired = fragment_expire(&delivery->incoming, now_ms);
    return expired ? delivery_fail(delivery, DELIVERY_ERR_TIMEOUT) : DELIVERY_OK;
}

static delivery_status_t delivery_frame(delivery_t *delivery, delivery_frame_t *out,
                                        packet_message_t *message, packet_identity_t identity)
{
    assert(delivery && out && message);
    delivery_frame_t frame = {.bytes = {delivery->route}};
    packet_stream_t stream = packet_writer(frame.bytes + PACKET_ROUTE_BYTES, PACKET_BYTES);
    packet_ack_t ack = delivery->rx.ack;
    packet_status_t status = packet_frame(&stream, message, &ack, identity);
    if (status != PACKET_OK)
        return DELIVERY_ERR_ARG;
    frame.size = PACKET_ROUTE_BYTES + stream.position / PACKET_BYTE_BITS;
    delivery->reply = false;
    *out = frame;
    return DELIVERY_OK;
}
