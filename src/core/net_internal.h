#ifndef NN_NET_INTERNAL_H
#define NN_NET_INTERNAL_H

#include "nn3d/net.h"

/* Each carrier embeds this base first. Its immutable operations own the concrete storage. */
typedef struct {
    net_status_t (*poll)(net_t *, net_event_t *);
    net_status_t (*send)(net_t *, net_peer_t, const uint8_t *, size_t);
    net_status_t (*disconnect)(net_t *, net_peer_t);
    void (*destroy)(net_t *);
} net_ops_t;
struct net {
    const net_ops_t *ops;
    bool wss;
};

#endif
