/* dogeos_desktop.c: keep the game session on the main thread and HTTPS on one worker. */

#include <SDL3/SDL.h>
#include <assert.h>
#include <limits.h>
#include <stdlib.h>

#include "desktop_internal.h"
#include "dogeos_https.h"
#include "match_internal.h"

enum { SHUTDOWN_GRACE_MS = 250 };

struct dogeos_desktop {
    desktop_site_t site;
    dogeos_t *session;
    SDL_Thread *worker;
    /* Never hold the mutex during HTTPS. Pass data stays out of public events. */
    SDL_Mutex *mutex;
    SDL_Condition *changed;
    uint64_t requested;
    uint64_t stop_ms; /* Zero until shutdown. Shared by the current POST and revocation. */
    dogeos_event_t event;
    char item[DOGEOS_ITEM_MAX + 1];
    desktop_pass_t pass;
};

/* Sleep between attempts, skipping any request replaced while the worker was busy. */
static int SDLCALL desktop_worker(void *context);

/* With the mutex held, test whether this job still belongs to the game. */
static bool desktop_active(const desktop_job_t *job);

/* Release a partial or complete client after the worker has stopped. */
static void desktop_free(dogeos_desktop_t *client);

dogeos_status_t dogeos_desktop_create(dogeos_desktop_t **out, dogeos_t *session,
                                       const dogeos_desktop_config_t *config)
{
    if (!out || !session || !config)
        return DOGEOS_ERR_ARG;
    desktop_site_t site = {0};
    if (!desktop_site_init(&site, config))
        return DOGEOS_ERR_ARG;
    if (!https_init())
        return DOGEOS_UNAVAILABLE;
    dogeos_desktop_t *client = calloc(1, sizeof(*client));
    if (!client) {
        https_deinit();
        return DOGEOS_UNAVAILABLE;
    }
    client->site = site;
    client->session = session;
    client->mutex = SDL_CreateMutex();
    client->changed = SDL_CreateCondition();
    if (client->mutex && client->changed)
        client->worker = SDL_CreateThread(desktop_worker, "sign-in", client);
    if (!client->worker) {
        desktop_free(client);
        return DOGEOS_UNAVAILABLE;
    }
    dogeos_init(session);
    *out = client;
    return DOGEOS_OK;
}

dogeos_status_t dogeos_desktop_update(dogeos_desktop_t *client)
{
    if (!client)
        return DOGEOS_ERR_ARG;
    dogeos_event_t state = {0};
    dogeos_current(client->session, &state);
    SDL_LockMutex(client->mutex);
    if (state.request != client->requested) {
        match_clear(&client->pass, sizeof(client->pass));
        client->requested = state.request;
        SDL_SignalCondition(client->changed);
    }
    dogeos_event_t event = client->event;
    char item[DOGEOS_ITEM_MAX + 1];
    memcpy(item, client->item, sizeof(item));
    client->event = (dogeos_event_t){0};
    SDL_UnlockMutex(client->mutex);

    if (!event.request || event.request != state.request)
        return DOGEOS_OK;
    /* Session checks can replace an unread sign-in or refresh its display without
     * submitting a second sign-in event to the game. */
    bool refresh = state.kind == DOGEOS_SIGNED_IN && event.kind == DOGEOS_SIGNED_IN;
    dogeos_status_t status = refresh ? DOGEOS_OK : dogeos_report(client->session, &event);
    if (status == DOGEOS_OK && event.kind == DOGEOS_SIGNED_IN) {
        status = dogeos_set_item(client->session, event.request, item);
        if (status == DOGEOS_ERR_ARG)
            return dogeos_set_item(client->session, event.request, "");
    }
    if (status == DOGEOS_OK && event.kind == DOGEOS_PAIRING && !client->site.manual)
        (void)SDL_OpenURL(client->site.page);
    return status;
}

const char *dogeos_desktop_page(const dogeos_desktop_t *client)
{
    return client ? client->site.page : NULL;
}

void dogeos_desktop_destroy(dogeos_desktop_t *client)
{
    if (!client)
        return;
    SDL_LockMutex(client->mutex);
    client->stop_ms = desktop_now() + SHUTDOWN_GRACE_MS;
    SDL_SignalCondition(client->changed);
    SDL_UnlockMutex(client->mutex);
    SDL_WaitThread(client->worker, NULL);
    dogeos_deinit(client->session);
    desktop_free(client);
}

uint64_t desktop_now(void)
{
    return SDL_GetTicks();
}

bool desktop_wait(const desktop_job_t *job, uint64_t deadline)
{
    assert(job && job->client);
    dogeos_desktop_t *client = job->client;
    SDL_LockMutex(client->mutex);
    while (desktop_active(job) && (!client->pass.match[0] || client->pass.ready)) {
        uint64_t now = desktop_now();
        if (now >= deadline)
            break;
        uint64_t ms = deadline - now;
        Sint32 timeout = ms > INT_MAX ? INT_MAX : (Sint32)ms;
        SDL_WaitConditionTimeout(client->changed, client->mutex, timeout);
    }
    bool active = desktop_active(job);
    SDL_UnlockMutex(client->mutex);
    return active;
}

dogeos_status_t desktop_pass(dogeos_desktop_t *client, uint64_t request,
                             const char *match, char *out)
{
    assert(client && request && (!match || (match_name(match) && out)));
    SDL_LockMutex(client->mutex);
    desktop_pass_t *pass = &client->pass;
    dogeos_status_t status = DOGEOS_BUSY;
    if (client->requested != request) {
        status = DOGEOS_STALE;
    } else if (!match || pass->ready) {
        if (match && !strcmp(match, pass->match) && pass->value[0]) {
            memcpy(out, pass->value, sizeof(pass->value));
            status = DOGEOS_OK;
        } else {
            status = DOGEOS_UNAVAILABLE;
        }
        uint64_t serial = pass->serial + 1;
        match_clear(pass, sizeof(*pass));
        pass->serial = serial;
    } else if (!pass->match[0]) {
        memcpy(pass->match, match, strlen(match) + 1);
        SDL_SignalCondition(client->changed);
    }
    SDL_UnlockMutex(client->mutex);
    return status;
}

bool desktop_pending(const desktop_job_t *job, desktop_pass_t *pass)
{
    assert(job && job->client && pass);
    dogeos_desktop_t *client = job->client;
    SDL_LockMutex(client->mutex);
    bool pending = desktop_active(job) && client->pass.match[0] && !client->pass.ready;
    if (pending)
        *pass = client->pass;
    SDL_UnlockMutex(client->mutex);
    return pending;
}

void desktop_complete(const desktop_job_t *job, const desktop_pass_t *pass)
{
    assert(job && job->client && pass);
    dogeos_desktop_t *client = job->client;
    SDL_LockMutex(client->mutex);
    if (desktop_active(job) && client->pass.serial == pass->serial) {
        memcpy(client->pass.value, pass->value, sizeof(pass->value));
        client->pass.ready = true;
    }
    SDL_UnlockMutex(client->mutex);
}

bool desktop_should_abort(void *context)
{
    dogeos_desktop_t *client = context;
    assert(client);
    SDL_LockMutex(client->mutex);
    uint64_t deadline = client->stop_ms;
    SDL_UnlockMutex(client->mutex);
    return deadline && desktop_now() >= deadline;
}

void desktop_publish(const desktop_job_t *job, const dogeos_event_t *event, const char *item)
{
    assert(job && job->client && event && event->request == job->request && item);
    dogeos_desktop_t *client = job->client;
    SDL_LockMutex(client->mutex);
    if (desktop_active(job)) {
        client->event = *event;
        size_t length = strlen(item);
        memset(client->item, 0, sizeof(client->item));
        if (length < sizeof(client->item))
            memcpy(client->item, item, length);
    }
    SDL_UnlockMutex(client->mutex);
}

static int SDLCALL desktop_worker(void *context)
{
    dogeos_desktop_t *client = context;
    assert(client != NULL);
    desktop_job_t job = {.client = client, .site = &client->site};
    SDL_LockMutex(client->mutex);
    while (!client->stop_ms) {
        if (!client->requested || client->requested == job.request) {
            SDL_WaitCondition(client->changed, client->mutex);
            continue;
        }
        job.request = client->requested;
        SDL_UnlockMutex(client->mutex);
        desktop_run(&job);
        SDL_LockMutex(client->mutex);
    }
    SDL_UnlockMutex(client->mutex);
    return 0;
}

static bool desktop_active(const desktop_job_t *job)
{
    assert(job && job->client);
    return !job->client->stop_ms && job->client->requested == job->request;
}

static void desktop_free(dogeos_desktop_t *client)
{
    assert(client != NULL);
    SDL_DestroyCondition(client->changed);
    SDL_DestroyMutex(client->mutex);
    match_clear(&client->pass, sizeof(client->pass));
    free(client);
    https_deinit();
}
