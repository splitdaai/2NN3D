#ifndef NN_JOBS_H
#define NN_JOBS_H

#include "nn3d/physics.h"

enum { JOBS_MAX_WORKERS = 8, JOBS_MAX_ITEMS = 4096, JOBS_MAX_WORLDS = 64 };

typedef enum {
    JOBS_OK = 0,
    JOBS_ERR_ARG = -1,
    JOBS_ERR_ALLOC = -2,
    JOBS_ERR_BUSY = -3,
    JOBS_ERR_TASK = -4
} jobs_status_t;

typedef struct jobs jobs_t;

/* Each invocation owns one index. Read only immutable shared data and write disjoint
 * outputs. Never wait for another index, mutate the pool or access a graphics context.
 * Return false to report an item failure. */
typedef bool (*jobs_fn)(void *context, size_t index);

typedef struct {
    jobs_fn execute;
    void *context;
    size_t count;
} jobs_batch_t;

/* Create one fixed pool. Request at most JOBS_MAX_WORKERS background workers. The caller
 * also runs work. Zero requests, browsers and unavailable threads use the caller alone.
 * Check jobs_workers for actual capacity, which can be below the request. */
jobs_status_t jobs_create(jobs_t **out, size_t workers);

/* Number of background workers. Returns zero for NULL. */
size_t jobs_workers(const jobs_t *pool);

/* Submit at most JOBS_MAX_ITEMS. A zero count does nothing. All callbacks finish before
 * return, including after a failure. On JOBS_ERR_TASK, first_failed receives the lowest
 * failed index, independent of execution order. On success it receives SIZE_MAX. Pass
 * NULL to omit it. Invalid arguments and nested or concurrent submissions leave it alone.
 * Borrow inputs and outputs only through this call. Combine outputs in index order. */
jobs_status_t jobs_run(jobs_t *pool, jobs_batch_t batch, size_t *first_failed);

typedef struct {
    physics_world_t *world;
    const terrain_t *terrain;
    physics_status_t status;
} jobs_world_t;

/* Advance up to JOBS_MAX_WORLDS independent physics worlds by one fixed step each.
 * Every world needs its own scene. Terrain can be shared read-only. Invalid batch shapes
 * fail before any step. Each simulation writes its own status and contact report. On
 * JOBS_ERR_TASK, inspect all statuses. Successful steps stand. As with physics_step, call
 * scene_update before queries. Keep graph edits and lifetime allocation outside the batch. */
jobs_status_t jobs_step(jobs_t *pool, jobs_world_t *worlds, size_t count, float dt_s);

/* Stop and join idle workers before releasing the pool. NULL is harmless. Only the
 * owner may destroy the pool, with no concurrent users. A callback receives JOBS_ERR_BUSY. */
jobs_status_t jobs_destroy(jobs_t *pool);

#endif /* NN_JOBS_H */
