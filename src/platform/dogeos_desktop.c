/* dogeos_desktop.c: keep the game session on the main thread and HTTPS on one worker. */

#include "desktop_internal.h"
#include "dogeos_https.h"

#include <SDL3/SDL.h>
#include <assert.h>
#include <limits.h>
#include <stdlib.h>

struct dogeos_desktop {
    desktop_site_t site;
    dogeos_t *session;
    SDL_Thread *worker;
    /* The mutex guards only the request ID, stop flag and latest public event. */
    SDL_Mutex *mutex;
    SDL_Condition *changed;
    uint64_t requested;
    bool stopping;
    dogeos_event_t event;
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
        client->requested = state.request;
        SDL_SignalCondition(client->changed);
    }
    dogeos_event_t event = client->event;
    client->event = (dogeos_event_t){0};
    SDL_UnlockMutex(client->mutex);

    if (!event.request || event.request != state.request)
        return DOGEOS_OK;
    dogeos_status_t status = dogeos_report(client->session, &event);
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
    client->stopping = true;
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
    while (desktop_active(job)) {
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

void desktop_publish(const desktop_job_t *job, const dogeos_event_t *event)
{
    assert(job && job->client && event && event->request == job->request);
    dogeos_desktop_t *client = job->client;
    SDL_LockMutex(client->mutex);
    if (desktop_active(job))
        client->event = *event;
    SDL_UnlockMutex(client->mutex);
}

static int SDLCALL desktop_worker(void *context)
{
    dogeos_desktop_t *client = context;
    assert(client != NULL);
    desktop_job_t job = {.client = client, .site = &client->site};
    SDL_LockMutex(client->mutex);
    while (!client->stopping) {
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
    return !job->client->stopping && job->client->requested == job->request;
}

static void desktop_free(dogeos_desktop_t *client)
{
    assert(client != NULL);
    SDL_DestroyCondition(client->changed);
    SDL_DestroyMutex(client->mutex);
    free(client);
    https_deinit();
}
