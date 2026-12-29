#ifndef NN_DOGEOS_GATE_H
#define NN_DOGEOS_GATE_H

#include "nn3d/dogeos_match.h"
#include "nn3d/server.h"

typedef struct dogeos_gate dogeos_gate_t;

/* Dedicated private WebSocket listener behind a trusted TLS proxy. Borrow all settings
 * until destroy. secret is a server-only credential for this one match. */
typedef struct {
    server_t *server;
    net_t *listener;
    const char *origin;
    const char *match;
    const char *secret;
    const char *ca_file;
} dogeos_gate_config_t;

/* Initialize before running the server. The listener must never accept public plaintext. */
dogeos_status_t dogeos_gate_create(dogeos_gate_t **out, const dogeos_gate_config_t *config);

/* Feed every event before game logic. During admission only the gate may read messages.
 * On SERVER_TICK progress pending requests and remove failed or silent peers. */
void dogeos_gate_event(dogeos_gate_t *gate, const server_event_t *event);

/* Return a borrowed player ID only for a currently admitted generation. NULL means
 * deny all gameplay and game sends. Do not broadcast to unverified transport peers. */
const char *dogeos_gate_player(const dogeos_gate_t *gate, nn_ref_t ref);

/* Cancel pending requests and release all bindings. NULL is harmless. */
void dogeos_gate_destroy(dogeos_gate_t *gate);

#endif /* NN_DOGEOS_GATE_H */
