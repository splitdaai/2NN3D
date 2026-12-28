#ifndef NN_DESKTOP_INTERNAL_H
#define NN_DESKTOP_INTERNAL_H

#include "nn3d/dogeos_desktop.h"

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

/* Replace undelivered progress for this job. Only public data crosses to the game. */
void desktop_publish(const desktop_job_t *job, const dogeos_event_t *event);

#endif /* NN_DESKTOP_INTERNAL_H */
