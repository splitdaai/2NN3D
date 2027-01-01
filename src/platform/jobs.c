/* Persistent workers take fixed stripes of a borrowed batch. No per-tick allocation. */
#include <assert.h>
#ifdef NN3D_JOB_THREADS
#include <pthread.h>
#endif
#include <stdatomic.h>
#include <stdlib.h>

#include "nn3d/jobs.h"

#ifdef NN3D_JOB_THREADS
typedef struct {
    jobs_t *pool;
    pthread_t thread;
    size_t lane;
    bool ready;
} jobs_worker_t;
#endif

struct jobs {
    atomic_bool busy;
    size_t count;
#ifdef NN3D_JOB_THREADS
    jobs_worker_t workers[JOBS_MAX_WORKERS];
    pthread_mutex_t lock;
    pthread_cond_t start;
    pthread_cond_t done;
    jobs_batch_t batch;
    size_t pending;
    size_t failed;
    bool stop;
    bool initialized;
#endif
};

/* Execute this lane's indices once each, retaining the first failure. */
static size_t jobs_execute(jobs_batch_t batch, size_t lane, size_t stride);

#ifdef NN3D_JOB_THREADS
/* Start as many requested workers as possible. Keep a usable serial pool on failure. */
static void jobs_start(jobs_t *pool, size_t workers);

/* Wait for assigned work, returning when the owner stops the pool. */
static void *jobs_worker(void *arg);

/* Publish a new batch, execute lane zero and wait for every participating worker. */
static size_t jobs_dispatch(jobs_t *pool, jobs_batch_t batch);

/* Wake and join every created thread, then release synchronization primitives. */
static void jobs_stop(jobs_t *pool);
#endif

jobs_status_t jobs_create(jobs_t **out, size_t workers)
{
    if (!out || workers > JOBS_MAX_WORKERS)
        return JOBS_ERR_ARG;
    jobs_t *pool = calloc(1, sizeof(*pool));
    if (!pool)
        return JOBS_ERR_ALLOC;
    atomic_init(&pool->busy, false);
#ifdef NN3D_JOB_THREADS
    if (workers)
        jobs_start(pool, workers);
#endif
    *out = pool;
    return JOBS_OK;
}

size_t jobs_workers(const jobs_t *pool)
{
    return pool ? pool->count : 0;
}

jobs_status_t jobs_run(jobs_t *pool, jobs_batch_t batch, size_t *first_failed)
{
    if (!pool || batch.count > JOBS_MAX_ITEMS || (batch.count && !batch.execute))
        return JOBS_ERR_ARG;
    if (atomic_exchange(&pool->busy, true))
        return JOBS_ERR_BUSY;
    size_t failed;
#ifdef NN3D_JOB_THREADS
    if (pool->count && batch.count > 1)
        failed = jobs_dispatch(pool, batch);
    else
#endif
        failed = jobs_execute(batch, 0, 1);
    if (first_failed)
        *first_failed = failed;
    atomic_store(&pool->busy, false);
    return failed == SIZE_MAX ? JOBS_OK : JOBS_ERR_TASK;
}

jobs_status_t jobs_destroy(jobs_t *pool)
{
    if (!pool)
        return JOBS_OK;
    if (atomic_exchange(&pool->busy, true))
        return JOBS_ERR_BUSY;
#ifdef NN3D_JOB_THREADS
    if (pool->initialized)
        jobs_stop(pool);
#endif
    free(pool);
    return JOBS_OK;
}

static size_t jobs_execute(jobs_batch_t batch, size_t lane, size_t stride)
{
    assert(stride && lane < stride && batch.count <= JOBS_MAX_ITEMS);
    size_t failed = SIZE_MAX;
    for (size_t i = lane; i < batch.count; i += stride) {
        if (!batch.execute(batch.context, i) && failed == SIZE_MAX)
            failed = i;
    }
    return failed;
}

#ifdef NN3D_JOB_THREADS
static void jobs_start(jobs_t *pool, size_t workers)
{
    assert(pool && workers <= JOBS_MAX_WORKERS);
    if (pthread_mutex_init(&pool->lock, NULL))
        return;
    if (pthread_cond_init(&pool->start, NULL)) {
        pthread_mutex_destroy(&pool->lock);
        return;
    }
    if (pthread_cond_init(&pool->done, NULL)) {
        pthread_cond_destroy(&pool->start);
        pthread_mutex_destroy(&pool->lock);
        return;
    }
    pool->initialized = true;
    while (pool->count < workers) {
        jobs_worker_t *worker = &pool->workers[pool->count];
        worker->pool = pool;
        worker->lane = pool->count + 1;
        if (pthread_create(&worker->thread, NULL, jobs_worker, worker))
            break;
        pool->count++;
    }
}

static void *jobs_worker(void *arg)
{
    jobs_worker_t *worker = arg;
    jobs_t *pool = worker->pool;
    pthread_mutex_lock(&pool->lock);
    while (!pool->stop) {
        while (!worker->ready && !pool->stop)
            pthread_cond_wait(&pool->start, &pool->lock);
        if (pool->stop)
            break;
        worker->ready = false;
        jobs_batch_t batch = pool->batch;
        pthread_mutex_unlock(&pool->lock);
        size_t failed = jobs_execute(batch, worker->lane, pool->count + 1);
        pthread_mutex_lock(&pool->lock);
        if (failed < pool->failed)
            pool->failed = failed;
        assert(pool->pending);
        if (--pool->pending == 0)
            pthread_cond_signal(&pool->done);
    }
    pthread_mutex_unlock(&pool->lock);
    return NULL;
}

static size_t jobs_dispatch(jobs_t *pool, jobs_batch_t batch)
{
    assert(pool && pool->count && batch.count > 1);
    pthread_mutex_lock(&pool->lock);
    pool->batch = batch;
    pool->failed = SIZE_MAX;
    pool->pending = pool->count < batch.count ? pool->count : batch.count - 1;
    for (size_t i = 0; i < pool->pending; ++i)
        pool->workers[i].ready = true;
    pthread_cond_broadcast(&pool->start);
    pthread_mutex_unlock(&pool->lock);
    size_t failed = jobs_execute(batch, 0, pool->count + 1);
    pthread_mutex_lock(&pool->lock);
    while (pool->pending)
        pthread_cond_wait(&pool->done, &pool->lock);
    if (pool->failed < failed)
        failed = pool->failed;
    pool->batch = (jobs_batch_t){0};
    pthread_mutex_unlock(&pool->lock);
    return failed;
}

static void jobs_stop(jobs_t *pool)
{
    assert(pool && pool->initialized);
    pthread_mutex_lock(&pool->lock);
    pool->stop = true;
    pthread_cond_broadcast(&pool->start);
    pthread_mutex_unlock(&pool->lock);
    for (size_t i = 0; i < pool->count; ++i)
        pthread_join(pool->workers[i].thread, NULL);
    pthread_cond_destroy(&pool->done);
    pthread_cond_destroy(&pool->start);
    pthread_mutex_destroy(&pool->lock);
}
#endif
