#ifndef NN_DESKTOP_INTERNAL_H
#define NN_DESKTOP_INTERNAL_H

#include "nn3d/dogeos_desktop.h"
#include "nn3d/dogeos_match.h"

enum { DESKTOP_ORIGIN_BYTES = 272, DESKTOP_URL_BYTES = 512, DESKTOP_CA_BYTES = 1024 };

typedef struct {
    char origin[DESKTOP_ORIGIN_BYTES];
    char page[DESKTOP_URL_BYTES];
    char ca_file[DESKTOP_CA_BYTES];
    uint32_t chain;
    bool manual;
} desktop_site_t;

/* A single attempt on the worker. site is immutable for the worker's entire lifetime. */
typedef struct {
    dogeos_desktop_t *client;
    const desktop_site_t *site;
    uint64_t request;
} desktop_job_t;

/* Copy trusted settings to required storage. No response may supply a URL. */
bool desktop_site_init(desktop_site_t *site, const dogeos_desktop_config_t *config);

/* Run one request through closure, including best-effort cancellation or logout. */
void desktop_run(const desktop_job_t *job);

/* Monotonic milliseconds. Wait returns false on cancellation, replacement or shutdown. */
uint64_t desktop_now(void);
bool desktop_wait(const desktop_job_t *job, uint64_t deadline);

/* Worker callback. True after the client's shared shutdown grace period. */
bool desktop_should_abort(void *context);

/* Coalesce public progress and optional display item for one job. Copy before returning. */
void desktop_publish(const desktop_job_t *job, const dogeos_event_t *event, const char *item);

/* Private one-shot transfer between the signed-in worker and the WSS client. */
typedef struct {
    uint64_t serial;
    char match[DOGEOS_MATCH_MAX + 1];
    char value[DOGEOS_PASS_CHARS + 1];
    bool ready;
} desktop_pass_t;

/* Poll on the game thread. NULL match cancels even an in-flight transfer. */
dogeos_status_t desktop_pass(dogeos_desktop_t *client, uint64_t request,
                             const char *match, char *out);
/* Worker only. Copy a pending request, then publish its result if still current. */
bool desktop_pending(const desktop_job_t *job, desktop_pass_t *pass);
void desktop_complete(const desktop_job_t *job, const desktop_pass_t *pass);

#endif /* NN_DESKTOP_INTERNAL_H */
