#ifndef NN_DOGEOS_DESKTOP_H
#define NN_DOGEOS_DESKTOP_H

#include "nn3d/dogeos.h"

typedef struct dogeos_desktop dogeos_desktop_t;

/* Trusted game settings, copied at creation. origin is https://host[:port] without a
 * trailing slash. pair_path is an absolute path on that site. Set manual to handle
 * navigation yourself. ca_file optionally names a PEM trust bundle for a private site. */
typedef struct {
    const char *origin;
    const char *pair_path;
    uint32_t chain;
    const char *ca_file;
    bool manual;
} dogeos_desktop_config_t;

/* On the game thread, start an idle worker and initialize required session storage.
 * Keep session alive until destroy. Invalid settings give ERR_ARG. Missing resources
 * give UNAVAILABLE. Failure leaves both outputs unchanged. */
dogeos_status_t dogeos_desktop_create(dogeos_desktop_t **out, dogeos_t *session,
                                       const dogeos_desktop_config_t *config);

/* Pump once per frame, including during pause, after begin/cancel/logout and before poll.
 * Only this thread accesses the game session. A browser launch failure leaves the public
 * code available for manual entry. NULL gives ERR_ARG. */
dogeos_status_t dogeos_desktop_update(dogeos_desktop_t *client);

/* Borrow the fixed HTTPS page for manual entry until destroy. NULL gives NULL. */
const char *dogeos_desktop_page(const dogeos_desktop_t *client);

/* Stop and join the worker, then clear session storage. An in-flight request and
 * best-effort revocation share one short shutdown grace period. NULL is harmless. */
void dogeos_desktop_destroy(dogeos_desktop_t *client);

#endif /* NN_DOGEOS_DESKTOP_H */
