/* net.c: validates calls into the selected datagram carrier. */

#include "net_internal.h"

bool net_is_wss(const net_t *net)
{
    return net && net->wss;
}

net_status_t net_poll(net_t *net, net_event_t *out)
{
    if (net == NULL || out == NULL)
        return NET_ERR_ARG;
    return net->ops->poll(net, out);
}

net_status_t net_send(net_t *net, net_peer_t peer, const uint8_t *bytes, size_t size)
{
    if (net == NULL || (bytes == NULL && size != 0) || size > NET_DATAGRAM_BYTES)
        return NET_ERR_ARG;
    return net->ops->send(net, peer, bytes, size);
}

net_status_t net_disconnect(net_t *net, net_peer_t peer)
{
    if (net == NULL)
        return NET_ERR_ARG;
    return net->ops->disconnect(net, peer);
}

void net_destroy(net_t *net)
{
    if (net != NULL)
        net->ops->destroy(net);
}
