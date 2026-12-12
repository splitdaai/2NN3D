/* Repeatable CPU workloads. Compare builds compiled with the same toolchain and flags. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

#include "nn3d/physics.h"

enum { SAMPLES = 9, ROW = 32, WARMUP = 4, MAX_BATCH = 65536, SETUP_ERROR = 2 };
typedef enum { GRID, SHUFFLED, PAIRS, CROWDED, VERTICAL, SCENE, MOVING } layout_t;
static const char *const names[] = {
    "grid", "shuffled", "pairs", "crowded", "vertical", "interpolate", "animated"
};
static scene_t scene, presentation;
static physics_world_t world;
static vec3_t start[PHYSICS_MAX_BODIES];

/* Report seconds on a monotonic clock. */
static double now_s(void);

/* Randomize slots independently of physical location. */
static void shuffle(size_t *order, size_t count);

/* Set up an isolated world before warmup. */
static void prepare(layout_t layout, size_t count);

/* Execute a timed batch without allocating or writing output. */
static void run(layout_t layout, size_t count, size_t steps);

/* Ascending comparison for the median. */
static int compare(const void *a, const void *b);

/* Write a single summary row to stdout. */
static void measure(layout_t layout, size_t count);

static double now_s(void)
{
#ifdef _WIN32
    LARGE_INTEGER ticks, freq;
    QueryPerformanceCounter(&ticks);
    QueryPerformanceFrequency(&freq);
    return (double)ticks.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* Shuffle the same physical grid using a fixed seed. */
static void shuffle(size_t *order, size_t count)
{
    uint32_t seed = UINT32_C(20261211);
    for (size_t i = count; i > 1; i--) {
        seed = seed * UINT32_C(1664525) + UINT32_C(1013904223);
        size_t other = (size_t)seed % i;
        size_t t = order[i - 1];
        order[i - 1] = order[other];
        order[other] = t;
    }
}

/* All bodies are dynamic 1 m boxes with zero gravity. Slots start in row order. */
static void prepare(layout_t layout, size_t count)
{
    size_t order[PHYSICS_MAX_BODIES];
    for (size_t i = 0; i < count; i++)
        order[i] = i;
    if (layout == SHUFFLED)
        shuffle(order, count);
    if (scene_init(&scene) || physics_init(&world, &scene))
        exit(SETUP_ERROR);
    world.gravity_mps2 = vec_zero();
    for (size_t i = 0; i < count; i++) {
        size_t n, b;
        size_t k = order[i];
        float spacing = layout == CROWDED ? 0.87f : 2.0f;
        float x = (float)(k % ROW) * spacing;
        if (layout == PAIRS && k % 2 == 1)
            x -= 1.15f;
        start[i] = vec_make(x, 0, (float)(k / ROW) * spacing);
        if (layout == VERTICAL)
            start[i] = vec_make(0, (float)k * spacing, 0);
        if (scene_add(&scene, &n, NN_NONE) || scene_set_position(&scene, n, start[i]))
            exit(SETUP_ERROR);
        physics_desc_t d = { .node = n, .shape = PHYSICS_SHAPE_AABB,
                             .half_m = {0.5f, 0.5f, 0.5f}, .inverse_mass = 1 };
        if (physics_add(&world, &b, d))
            exit(SETUP_ERROR);
    }
    scene_update(&scene);
    if (scene_snapshot(&scene))
        exit(SETUP_ERROR);
    if (layout == MOVING) {
        for (size_t i = 0; i < count; i++) {
            vec3_t angles = vec_make(0.2f, (float)(i % ROW) * 0.1f, -0.5f);
            if (scene_set_rotation(&scene, i, quat_from_euler(angles)) ||
                scene_set_position(&scene, i, vec_add(start[i], vec_up())) ||
                scene_set_scale(&scene, i, vec_make(0.5f, 1, 2)))
                exit(SETUP_ERROR);
        }
    }
}

/* Recreate overlaps on every iteration. These two workloads include pose reset time. */
static void run(layout_t layout, size_t count, size_t steps)
{
    for (size_t j = 0; j < steps; j++) {
        if (layout == SCENE || layout == MOVING) {
            if (scene_interpolate(&scene, &presentation, 0.5f))
                exit(SETUP_ERROR);
            continue;
        }
        if (layout == PAIRS || layout == CROWDED) {
            for (size_t i = 0; i < count; i++)
                scene.nodes[i].position = start[i];
        }
        if (physics_step(&world, NULL, 1.0f / 60.0f))
            exit(SETUP_ERROR);
    }
}

/* Sort the durations for reporting a median and range. */
static int compare(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Auto-size batches so both large and tiny worlds have enough timing resolution. */
static void measure(layout_t layout, size_t count)
{
    double ms[SAMPLES];
    size_t steps = 1;
    prepare(layout, count);
    run(layout, count, WARMUP);
    while (steps < MAX_BATCH) {
        double begin = now_s();
        run(layout, count, steps);
        if (now_s() - begin >= 0.006)
            break;
        steps *= 2;
    }
    for (size_t k = 0; k < SAMPLES; k++) {
        double begin = now_s();
        run(layout, count, steps);
        ms[k] = (now_s() - begin) * 1000 / (double)steps;
    }
    qsort(ms, SAMPLES, sizeof(ms[0]), compare);
    printf("%s,%zu,%zu,%.8f,%.8f,%.8f\n", names[layout], count, steps, ms[SAMPLES / 2],
           ms[0], ms[SAMPLES - 1]);
    fflush(stdout);
}

int main(void)
{
    const size_t sizes[] = { 8, 32, 128, 512, 1024 };
    puts("layout,objects,batch_steps,median_ms,min_ms,max_ms");
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        size_t n = sizes[i];
        if (n > PHYSICS_MAX_BODIES || n > SCENE_MAX_NODES)
            continue;
        measure(GRID, n);
        measure(SHUFFLED, n);
        measure(PAIRS, n);
        measure(CROWDED, n);
        measure(VERTICAL, n);
        measure(SCENE, n);
        measure(MOVING, n);
    }
    return fflush(stdout) == 0 ? 0 : 1;
}
