/* Emscripten sign-in adapter. Only bounded public display data enters the game. */

#include <assert.h>
#include <string.h>

#include "nn3d/dogeos_web.h"

/* JS import. Bind the borrowed session until detach. Zero means no available host. */
extern uint32_t dogeos_web_attach(dogeos_t *session, size_t player_limit, size_t address_length,
                                  size_t item_limit);

/* JS import. Revoke the required session's closures before the caller frees it. */
extern void dogeos_web_detach(dogeos_t *session);

/* Wasm ABI returns a request as a BigInt, reserving zero for failure to begin. */
uint64_t dogeos_web_begin(dogeos_t *session);

/* Copy a required, terminated public string. A nonzero chain accompanies an address.
 * NULL or overlong text gives ERR_ARG. Propagate host validation and ordering errors. */
dogeos_status_t dogeos_web_progress(dogeos_t *session, uint64_t request, uint32_t chain,
                                    const char *text);

/* Close a request using a required, terminated reason. Unknown names give ERR_ARG.
 * Propagate stale request and ordering errors from the session. */
dogeos_status_t dogeos_web_finish(dogeos_t *session, uint64_t request, const char *reason);

dogeos_status_t dogeos_web_init(dogeos_t *session)
{
    if (session == NULL)
        return DOGEOS_ERR_ARG;
    uint32_t attached = dogeos_web_attach(session, DOGEOS_PLAYER_MAX, DOGEOS_ADDRESS_CHARS,
                                          DOGEOS_ITEM_MAX);
    if (!attached)
        return DOGEOS_UNAVAILABLE;
    return dogeos_init(session);
}

void dogeos_web_deinit(dogeos_t *session)
{
    if (session == NULL)
        return;
    dogeos_web_detach(session);
    dogeos_deinit(session);
}

uint64_t dogeos_web_begin(dogeos_t *session)
{
    uint64_t request = 0;
    dogeos_status_t status = dogeos_begin(session, &request);
    assert(status != DOGEOS_OK || request != 0);
    return status == DOGEOS_OK ? request : 0;
}

dogeos_status_t dogeos_web_progress(dogeos_t *session, uint64_t request, uint32_t chain,
                                    const char *text)
{
    if (!session || !text)
        return DOGEOS_ERR_ARG;
    dogeos_event_t event = {
        .request = request,
        .kind = chain ? DOGEOS_CONNECTED : DOGEOS_SIGNED_IN,
        .chain = chain
    };
    for (size_t i = 0; i < sizeof(event.text); ++i) {
        if (!text[i])
            return dogeos_report(session, &event);
        event.text[i] = text[i];
    }
    return DOGEOS_ERR_ARG;
}

dogeos_status_t dogeos_web_finish(dogeos_t *session, uint64_t request, const char *reason)
{
    static const char *const reasons[] = {
        [DOGEOS_REJECTED] = "rejected",
        [DOGEOS_CANCELLED] = "cancelled",
        [DOGEOS_EXPIRED] = "expired",
        [DOGEOS_FAILED] = "failed",
        [DOGEOS_SIGNED_OUT] = "logout"
    };
    if (!session || !reason)
        return DOGEOS_ERR_ARG;
    for (size_t i = DOGEOS_REJECTED; i <= DOGEOS_SIGNED_OUT; ++i) {
        if (strcmp(reason, reasons[i]) == 0) {
            dogeos_event_t event = {.request = request, .kind = (dogeos_kind_t)i};
            return dogeos_report(session, &event);
        }
    }
    return DOGEOS_ERR_ARG;
}
