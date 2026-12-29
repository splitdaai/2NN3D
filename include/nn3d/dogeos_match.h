#ifndef NN_DOGEOS_MATCH_H
#define NN_DOGEOS_MATCH_H

#include "nn3d/dogeos_desktop.h"
#include "nn3d/net.h"

enum {
    DOGEOS_MATCH_MAX = 48,
    DOGEOS_PASS_CHARS = 43,
    DOGEOS_MATCH_PROTOCOL = 238,
    DOGEOS_MATCH_VERSION = 1
};

typedef struct dogeos_match dogeos_match_t;

typedef enum {
    DOGEOS_MATCH_IDLE,
    DOGEOS_MATCH_CONNECTING,
    DOGEOS_MATCH_JOINED,
    DOGEOS_MATCH_REFUSED
} dogeos_match_phase_t;

/* Keep the strings and live sign-in host alive until destroy. One client per host.
 * Use secure WebSocket. Desktop needs a trusted host, port and origin. On web leave
 * desktop, host and port zero to use the page's HTTPS authority. */
typedef struct {
    net_config_t connection;
    const char *match;
    dogeos_t *session;
    dogeos_desktop_t *desktop;
} dogeos_match_config_t;

/* Create one admission client. No connection starts until the host verifies a player. */
dogeos_status_t dogeos_match_create(dogeos_match_t **out, const dogeos_match_config_t *config);

/* Pump after sign-in each frame, including while paused. One attempt per sign-in.
 * Logout drops the connection. A new sign-in always requests a new pass. */
dogeos_match_phase_t dogeos_match_update(dogeos_match_t *match);

/* Drop the connection and outstanding request before destroying the sign-in host. */
void dogeos_match_destroy(dogeos_match_t *match);

#endif /* NN_DOGEOS_MATCH_H */
