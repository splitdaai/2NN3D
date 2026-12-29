#ifndef NN_DOGEOS_HTTPS_H
#define NN_DOGEOS_HTTPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { HTTPS_BODY_LIMIT = 4096 };

typedef struct {
    const char *origin;
    const char *ca_file;
    const char *route;
    const char *bearer;
    const char *body; /* Optional JSON, defaults to an empty object. */
    bool (*should_abort)(void *context);
    void *context;
} https_request_t;

typedef struct {
    long status;
    uint64_t retry_ms;
    size_t size;
    char body[HTTPS_BODY_LIMIT + 1];
} https_reply_t;

/* Initialize before starting the worker and release after joining it. */
bool https_init(void);
void https_deinit(void);

/* Blocking HTTPS POST on the worker only. Required output is reset on entry.
 * A transport failure leaves status zero. Never follow a redirect or print a response. */
void https_post(const https_request_t *request, https_reply_t *reply);

#endif /* NN_DOGEOS_HTTPS_H */
