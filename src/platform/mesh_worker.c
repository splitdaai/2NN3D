/* mesh_worker.c: a native single-flight mailbox. No device calls on this thread. */

#include <SDL3/SDL.h>
#include <assert.h>
#include <stdlib.h>

#include "../core/mesh_stream_internal.h"

struct mesh_worker {
    SDL_Thread *thread;
    SDL_Semaphore *wake;
    SDL_Semaphore *ready;
    SDL_AtomicInt stop;
    SDL_AtomicInt cancel;
    const mesh_file_t *file;
    mesh_cpu_t cpu;
    mesh_status_t status;
};

/* The two semaphores transfer exclusive ownership of the mailbox in each direction. */
static int SDLCALL mesh_worker_run(void *opaque);

mesh_worker_t *mesh_worker_create(void)
{
    mesh_worker_t *worker = calloc(1, sizeof(*worker));
    if (!worker)
        return NULL;
    worker->wake = SDL_CreateSemaphore(0);
    worker->ready = SDL_CreateSemaphore(0);
    if (worker->wake && worker->ready)
        worker->thread = SDL_CreateThread(mesh_worker_run, "mesh pages", worker);
    if (!worker->thread) {
        mesh_worker_destroy(worker);
        return NULL;
    }
    return worker;
}

void mesh_worker_submit(mesh_worker_t *worker, const mesh_file_t *file)
{
    assert(worker && worker->thread && file);
    SDL_SetAtomicInt(&worker->cancel, 0);
    worker->file = file;
    SDL_SignalSemaphore(worker->wake);
}

void mesh_worker_cancel(mesh_worker_t *worker)
{
    assert(worker);
    SDL_SetAtomicInt(&worker->cancel, 1);
}

bool mesh_worker_take(mesh_worker_t *worker, mesh_cpu_t *out, mesh_status_t *status)
{
    assert(worker && out && status);
    if (!SDL_TryWaitSemaphore(worker->ready))
        return false;
    *out = worker->cpu;
    worker->cpu = (mesh_cpu_t){0};
    *status = worker->status;
    return true;
}

void mesh_worker_destroy(mesh_worker_t *worker)
{
    if (!worker)
        return;
    if (worker->thread) {
        SDL_SetAtomicInt(&worker->stop, 1);
        SDL_SignalSemaphore(worker->wake);
        SDL_WaitThread(worker->thread, NULL);
    }
    mesh_cpu_deinit(&worker->cpu);
    SDL_DestroySemaphore(worker->ready);
    SDL_DestroySemaphore(worker->wake);
    free(worker);
}

static int SDLCALL mesh_worker_run(void *opaque)
{
    mesh_worker_t *worker = opaque;
    for (;;) {
        SDL_WaitSemaphore(worker->wake);
        if (SDL_GetAtomicInt(&worker->stop))
            return 0;
        worker->status = MESH_OK;
        if (!SDL_GetAtomicInt(&worker->cancel))
            worker->status = mesh_page_read(&worker->cpu, worker->file);
        SDL_SignalSemaphore(worker->ready);
    }
}
