/* stream.c: exercise a real worker, GL context and the native lifetime boundaries. */

#include <stdlib.h>

#include "gpu.h"
#include "nn3d/host.h"
#include "nn3d/mesh_stream.h"

enum { GPU_STREAM_ALLOWANCE = 4096, GPU_STREAM_TIMEOUT_NS = 2000000000 };

typedef struct {
    mesh_stream_t *stream;
    renderer_t *renderer;
    scene_t *scene;
} gpu_stream_t;

/* Drive a fixed view until the current job finishes. Fail if a worker stalls. */
static mesh_stream_frame_t gpu_stream_wait(gpu_stream_t *test, size_t allowance);

/* A permanent decode limit must not starve the next page. An upload limit can recover. */
static bool gpu_stream_limits(gpu_stream_t *test);

/* Drop a stale result even when a matching request arrives before the worker finishes. */
static bool gpu_stream_cancel(gpu_stream_t *test);

/* Verify residency and eviction on slot reuse, then destroy with work outstanding. */
static bool gpu_stream_resident(gpu_stream_t *test);

/* End one stream mid-read, then check a fresh stream with too little residency. */
static bool gpu_stream_bounds(gpu_stream_t *test);

gpu_status_t gpu_check_stream(void)
{
    char path[PATH_BYTES];
    char bad[PATH_BYTES];
    if (gpu_asset_path(path, sizeof(path), "assets/ridge.obj") != GPU_OK ||
        gpu_asset_path(bad, sizeof(bad), "overlong.obj") != GPU_OK)
        return GPU_ERR_ASSET;
    const mesh_source_t files[] = {{.path = bad}, {.path = path}};
    gpu_stream_t test = {0};
    if (mesh_stream_create(&test.stream, files, 2, GPU_STREAM_ALLOWANCE) != MESH_OK)
        return GPU_ERR_ALLOC;
    path[0] = bad[0] = 0; /* The stream must own a copy of both paths. */
    scene_detail_t detail = {
        .count = 2, .cache = mesh_stream_cache(test.stream), .max_error_px = 1, .radius_m = 16,
        .levels = {{.slot = 0, .error_m = 0.1f}, {.slot = 1, .error_m = 0.3f}}
    };
    test.renderer = calloc(1, sizeof(*test.renderer));
    test.scene = calloc(1, sizeof(*test.scene));
    gpu_status_t result = GPU_ERR_ALLOC;
    if (test.renderer && test.scene) {
        test.scene->count = 1;
        test.scene->nodes[0] = (scene_node_t){.occupied = true, .generation = 1, .detail = &detail};
        test.renderer->request_slots = 1;
        test.renderer->planar.collected = true;
        test.renderer->planar.queue.history[0] = (draw_history_t){.generation = 1, .requested = 0};
        bool ok = gpu_stream_limits(&test) && gpu_stream_cancel(&test) &&
                  gpu_stream_resident(&test) && gpu_stream_bounds(&test);
        result = ok ? GPU_OK : GPU_ERR_RUN;
    }
    free(test.scene);
    free(test.renderer);
    mesh_stream_destroy(test.stream);
    return result;
}

static mesh_stream_frame_t gpu_stream_wait(gpu_stream_t *test, size_t allowance)
{
    uint64_t start = host_ticks_ns();
    do {
        mesh_stream_frame_t frame = mesh_stream_step(test->stream, test->renderer,
                                                     test->scene, allowance);
        if (frame.status != MESH_OK || frame.discarded || frame.uploaded_bytes || !frame.pending)
            return frame;
    } while (host_ticks_ns() - start < GPU_STREAM_TIMEOUT_NS);
    return (mesh_stream_frame_t){.status = MESH_ERR_WORKER};
}

static bool gpu_stream_limits(gpu_stream_t *test)
{
    mesh_stream_frame_t paused = mesh_stream_step(test->stream, test->renderer, test->scene, 0);
    if (paused.status != MESH_OK || paused.pending)
        return false;
    mesh_stream_frame_t bad = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    if (bad.status != MESH_ERR_LIMIT || bad.pending || bad.uploaded_bytes)
        return false;
    mesh_stream_frame_t small = gpu_stream_wait(test, 1);
    if (small.status != MESH_ERR_LIMIT || small.pending || small.uploaded_bytes)
        return false;
    mesh_stream_frame_t retry = mesh_stream_step(test->stream, test->renderer, test->scene, 1);
    const mesh_cache_t *cache = mesh_stream_cache(test->stream);
    return retry.status == MESH_OK && !retry.pending && !cache->used_bytes;
}

static bool gpu_stream_cancel(gpu_stream_t *test)
{
    renderer_t *renderer = test->renderer;
    mesh_stream_frame_t started = mesh_stream_step(test->stream, renderer, test->scene,
                                                   GPU_STREAM_ALLOWANCE);
    if (!started.pending)
        return false;
    renderer->planar.collected = false;
    mesh_stream_frame_t canceled = mesh_stream_step(test->stream, renderer, test->scene, 0);
    renderer->planar.collected = true;
    renderer->planar.queue.history[0].requested = 1;
    if (canceled.pending)
        canceled = gpu_stream_wait(test, 0);
    return canceled.status == MESH_OK && canceled.discarded && !canceled.uploaded_bytes;
}

static bool gpu_stream_resident(gpu_stream_t *test)
{
    const mesh_cache_t *cache = mesh_stream_cache(test->stream);
    mesh_stream_frame_t done = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    if (done.status != MESH_OK || !done.uploaded_bytes ||
        done.uploaded_bytes != cache->used_bytes ||
        mesh_cache_get(cache, 1).index_count != 36 || mesh_is_live(mesh_cache_get(cache, 0)))
        return false;
    ++test->scene->nodes[0].generation;
    mesh_stream_frame_t stale = mesh_stream_step(test->stream, test->renderer, test->scene, 0);
    if (stale.evicted_bytes != done.uploaded_bytes || cache->used_bytes)
        return false;
    ++test->renderer->planar.queue.history[0].generation;
    mesh_stream_frame_t next = mesh_stream_step(test->stream, test->renderer, test->scene,
                                                GPU_STREAM_ALLOWANCE);
    return next.pending;
}

static bool gpu_stream_bounds(gpu_stream_t *test)
{
    char path[PATH_BYTES];
    if (gpu_asset_path(path, sizeof(path), "assets/ridge.obj") != GPU_OK)
        return false;
    mesh_stream_destroy(test->stream);
    const mesh_source_t file = {.path = path};
    if (mesh_stream_create(&test->stream, &file, 1, 1) != MESH_OK)
        return false;
    scene_detail_t detail = {
        .count = 1, .cache = mesh_stream_cache(test->stream), .max_error_px = 1, .radius_m = 16,
        .levels = {{.slot = 0, .error_m = 0.1f}}
    };
    test->scene->nodes[0].detail = &detail;
    test->renderer->planar.queue.history[0].requested = 0;
    mesh_stream_frame_t full = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    mesh_stream_frame_t idle = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    test->scene->nodes[0].detail = NULL;
    return full.status == MESH_ERR_LIMIT && idle.status == MESH_OK &&
           !idle.pending && !detail.cache->used_bytes;
}
