/* Exercise real worker lanes and compare every fixed tick against the serial solver. */
#include "nn3d/jobs.h"
#include "nn3d/replay.h"

#include <math.h>
#include <stdio.h>
#ifdef NN3D_JOB_THREADS
#include <pthread.h>
#endif

enum { TEST_WORLDS = 5, TEST_LANES = 3, TEST_STEPS = 180 };
static const float STEP_S = 1.0f / 60;

typedef struct {
    jobs_t *pool;
    size_t hits[JOBS_MAX_ITEMS];
    bool nested_busy;
#ifdef NN3D_JOB_THREADS
    pthread_t lanes[TEST_LANES];
#endif
} test_batch_t;

typedef struct {
    scene_t scene;
    physics_world_t physics;
} test_world_t;

/* Record every callback, deliberately failing out of the caller's lane. */
static bool test_item(void *context, size_t index);

/* Check every lane, first-error reduction, input validation and reuse after failure. */
static bool test_batch(jobs_t *pool, size_t expected);

/* Set up a moving sphere crossing a trigger and colliding with a static sphere. */
static bool test_world_init(test_world_t *world, float speed);

/* Compare the actual replay digest and contact order, ignoring allocation lifetimes. */
static bool test_same(const physics_world_t *a, const physics_world_t *b);

/* Verify exact solver results under repeated dispatch with uneven batch sizes. */
static bool test_simulate(jobs_t *pool);

/* Reject overlapping writers before any tick and isolate a failed world's report. */
static bool test_errors(jobs_t *pool);

/* Release idle and active-then-idle pools repeatedly. */
static bool test_lifetime(void);

int main(void)
{
    if (!test_lifetime())
        return 1;
    for (size_t workers = 0; workers < TEST_LANES; ++workers) {
        jobs_t *pool = NULL;
        if (jobs_create(&pool, workers) != JOBS_OK)
            return 1;
#ifdef NN3D_JOB_THREADS
        size_t expected = workers;
#else
        size_t expected = 0;
#endif
        bool ok = test_batch(pool, expected) && test_simulate(pool) && test_errors(pool);
        if (jobs_destroy(pool) != JOBS_OK || !ok) {
            fprintf(stderr, "Job checks failed for %zu workers\n", expected);
            return 1;
        }
        printf("PASS %zu requested, %zu workers, %d worlds, %d identical ticks\n",
               workers, expected, TEST_WORLDS, TEST_STEPS);
    }
    return 0;
}

static bool test_item(void *context, size_t index)
{
    test_batch_t *trial = context;
    trial->hits[index]++;
#ifdef NN3D_JOB_THREADS
    if (index < TEST_LANES)
        trial->lanes[index] = pthread_self();
#endif
    if (index == 1) {
        trial->nested_busy = jobs_run(trial->pool, (jobs_batch_t){0}, NULL) == JOBS_ERR_BUSY &&
                             jobs_destroy(trial->pool) == JOBS_ERR_BUSY;
    }
    return index != 1 && index != 2 && index != 3;
}

static bool test_batch(jobs_t *pool, size_t expected)
{
    static test_batch_t trial;
    trial = (test_batch_t){.pool = pool};
    jobs_batch_t batch = {.execute = test_item, .context = &trial, .count = JOBS_MAX_ITEMS};
    size_t failed = 0;
    if (jobs_workers(pool) != expected ||
        jobs_run(pool, batch, &failed) != JOBS_ERR_TASK || failed != 1 || !trial.nested_busy)
        return false;
    for (size_t i = 0; i < JOBS_MAX_ITEMS; ++i) {
        if (trial.hits[i] != 1)
            return false;
    }
#ifdef NN3D_JOB_THREADS
    for (size_t i = 0; i <= expected; ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (pthread_equal(trial.lanes[i], trial.lanes[j]))
                return false;
        }
    }
#endif
    batch.count = SIZE_MAX;
    if (jobs_run(pool, batch, &failed) != JOBS_ERR_ARG || failed != 1)
        return false;
    batch.count = 1;
    if (jobs_run(pool, batch, &failed) != JOBS_OK || failed != SIZE_MAX || trial.hits[0] != 2)
        return false;
    batch.execute = NULL;
    return jobs_run(pool, batch, NULL) == JOBS_ERR_ARG &&
           jobs_run(NULL, batch, NULL) == JOBS_ERR_ARG &&
           jobs_run(pool, (jobs_batch_t){0}, NULL) == JOBS_OK;
}

static bool test_world_init(test_world_t *world, float speed)
{
    physics_world_t *physics = &world->physics;
    if (scene_init(&world->scene) != SCENE_OK || physics_init(physics, &world->scene) != PHYSICS_OK)
        return false;
    physics->gravity_mps2 = (vec3_t){0};
    physics_desc_t body = {.shape = PHYSICS_SHAPE_SPHERE, .radius_m = 0.5f, .restitution = 1};
    for (size_t i = 0; i < 3; ++i) {
        size_t slot = NN_NONE;
        body.trigger = i == 1;
        body.inverse_mass = i == 0 ? 1 : 0;
        vec3_t position = {.x = (float)i * 2};
        if (scene_add(&world->scene, &body.node, NN_NONE) != SCENE_OK ||
            scene_set_position(&world->scene, body.node, position) != SCENE_OK ||
            physics_add(physics, &slot, body) != PHYSICS_OK || slot != i)
            return false;
    }
    return physics_set_velocity(physics, 0, (vec3_t){.x = speed}) == PHYSICS_OK;
}

static bool test_same(const physics_world_t *a, const physics_world_t *b)
{
    uint64_t left = 0, right = 0;
    if (replay_hash(a, &left) != REPLAY_OK || replay_hash(b, &right) != REPLAY_OK ||
        left != right || a->report.count != b->report.count ||
        a->report.overflow != b->report.overflow)
        return false;
    for (size_t i = 0; i < a->report.count; ++i) {
        physics_event_t x = a->report.events[i], y = b->report.events[i];
        if (x.kind != y.kind || x.a.slot != y.a.slot || x.b.slot != y.b.slot ||
            x.approach_mps != y.approach_mps || x.normal.x != y.normal.x ||
            x.normal.y != y.normal.y || x.normal.z != y.normal.z)
            return false;
    }
    return true;
}

static bool test_simulate(jobs_t *pool)
{
    static test_world_t serial[TEST_WORLDS], parallel[TEST_WORLDS];
    jobs_world_t batch[TEST_WORLDS] = {0};
    bool contact = false, begin = false, end = false;
    for (size_t i = 0; i < TEST_WORLDS; ++i) {
        float speed = (float)(i + 2);
        if (!test_world_init(&serial[i], speed) || !test_world_init(&parallel[i], speed))
            return false;
        batch[i].world = &parallel[i].physics;
    }
    for (size_t tick = 0; tick < TEST_STEPS; ++tick) {
        size_t count = 1 + tick % TEST_WORLDS;
        if (jobs_step(pool, batch, count, STEP_S) != JOBS_OK)
            return false;
        for (size_t i = 0; i < TEST_WORLDS; ++i) {
            physics_world_t *ref = &serial[i].physics;
            if (i < count && physics_step(ref, NULL, STEP_S) != PHYSICS_OK)
                return false;
            if (batch[i].status != PHYSICS_OK || !test_same(ref, batch[i].world))
                return false;
            for (size_t j = 0; j < ref->report.count; ++j) {
                physics_event_kind_t kind = ref->report.events[j].kind;
                contact |= kind == PHYSICS_CONTACT;
                begin |= kind == PHYSICS_TRIGGER_BEGIN;
                end |= kind == PHYSICS_TRIGGER_END;
            }
        }
    }
    return contact && begin && end;
}

static bool test_errors(jobs_t *pool)
{
    static test_world_t a, b;
    if (!test_world_init(&a, 2) || !test_world_init(&b, 3))
        return false;
    jobs_world_t batch[] = {{.world = &a.physics}, {.world = &a.physics}};
    if (jobs_step(pool, batch, 2, STEP_S) != JOBS_ERR_ARG ||
        jobs_step(pool, batch, 1, NAN) != JOBS_ERR_ARG ||
        jobs_step(pool, batch, JOBS_MAX_WORLDS + 1, STEP_S) != JOBS_ERR_ARG ||
        jobs_step(pool, NULL, 1, STEP_S) != JOBS_ERR_ARG)
        return false;
    batch[1].world = &b.physics;
    b.physics.scene = &a.scene;
    if (jobs_step(pool, batch, 2, STEP_S) != JOBS_ERR_ARG || a.scene.nodes[0].position.x != 0)
        return false;
    b.physics.scene = &b.scene;
    if (scene_remove(&b.scene, 0) != SCENE_OK)
        return false;
    return jobs_step(pool, batch, 2, STEP_S) == JOBS_ERR_TASK &&
           batch[0].status == PHYSICS_OK && a.scene.nodes[0].position.x > 0 &&
           batch[1].status == PHYSICS_ERR_SCENE;
}

static bool test_lifetime(void)
{
    jobs_t *pool = NULL;
    if (jobs_create(NULL, 0) != JOBS_ERR_ARG ||
        jobs_create(&pool, JOBS_MAX_WORKERS + 1) != JOBS_ERR_ARG ||
        jobs_workers(NULL) != 0 || jobs_destroy(NULL) != JOBS_OK)
        return false;
    for (size_t i = 0; i < 8; ++i) {
        if (jobs_create(&pool, JOBS_MAX_WORKERS) != JOBS_OK || jobs_destroy(pool) != JOBS_OK)
            return false;
    }
    return true;
}
