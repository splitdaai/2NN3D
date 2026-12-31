/* stream.c: exercise a real worker, GL context and the native lifetime boundaries. */

#include <math.h>
#include <stdlib.h>

#include "gpu.h"
#include "nn3d/host.h"
#include "nn3d/mesh_stream.h"

enum { GPU_STREAM_ALLOWANCE = 4096, GPU_STREAM_TIMEOUT_NS = 2000000000 };

typedef struct {
    mesh_stream_t *stream;
    renderer_t *renderer;
    scene_t *scene;
    render_pass_t pass;
    mesh_lookahead_t motion;
} gpu_stream_t;

/* Exercise the selected mode with a specific upload allowance. */
static mesh_stream_frame_t gpu_stream_step(gpu_stream_t *test, size_t allowance);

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

/* Prefetch the fine page for an approaching camera with no current request. */
static bool gpu_stream_predict(gpu_stream_t *test);

/* Supersede a forecast with reflected demand, then verify idle capacity can prefetch. */
static bool gpu_stream_redirect(gpu_stream_t *test, const mesh_cache_t *cache);

/* Prepare two pages just outside the frustum, using rotation alone. */
static bool gpu_stream_forecast(gpu_stream_t *test);

/* Turn at one radian per second while a worker decodes both future pages. */
static size_t gpu_stream_prepare(gpu_stream_t *test, const render_pass_t *pass);

/* Validate demand priority, the upload budget and unmodified draw histories. */
static bool gpu_stream_consume(gpu_stream_t *test, const render_pass_t *pass, size_t prepared);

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
                  gpu_stream_resident(&test) && gpu_stream_bounds(&test) &&
                  gpu_stream_predict(&test) && gpu_stream_forecast(&test);
        result = ok ? GPU_OK : GPU_ERR_RUN;
    }
    free(test.scene);
    free(test.renderer);
    mesh_stream_destroy(test.stream);
    return result;
}

static mesh_stream_frame_t gpu_stream_step(gpu_stream_t *test, size_t allowance)
{
    if (!test->pass.camera)
        return mesh_stream_step(test->stream, test->renderer, test->scene, allowance);
    mesh_lookahead_t motion = test->motion;
    motion.upload_bytes = allowance;
    return mesh_stream_step_ahead(test->stream, test->renderer, &test->pass, motion);
}

static mesh_stream_frame_t gpu_stream_wait(gpu_stream_t *test, size_t allowance)
{
    uint64_t start = host_ticks_ns();
    do {
        mesh_stream_frame_t frame = gpu_stream_step(test, allowance);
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

static bool gpu_stream_predict(gpu_stream_t *test)
{
    char path[PATH_BYTES];
    if (gpu_asset_path(path, sizeof(path), "assets/ridge.obj") != GPU_OK)
        return false;
    const mesh_source_t files[] = {{.path = path}, {.path = path}};
    mesh_stream_destroy(test->stream);
    if (mesh_stream_create(&test->stream, files, 2, 2 * GPU_STREAM_ALLOWANCE) != MESH_OK)
        return false;
    scene_detail_t detail = {
        .count = 2, .cache = mesh_stream_cache(test->stream), .max_error_px = 1, .radius_m = 16,
        .levels = {{.slot = 0, .error_m = 0.1f}, {.slot = 1, .error_m = 0.3f}}
    };
    scene_t *scene = test->scene;
    scene->count = 2;
    scene->nodes[0] = (scene_node_t){
        .occupied = true, .visible = true, .generation = 1, .detail = &detail,
        .world = mat_translate(vec_make(0, 0, -64)), .texture = {.id = 1},
        .mesh = {.vao = 1, .index_count = 3, .radius_m = 1}
    };
    scene->nodes[1] = (scene_node_t){.occupied = true, .generation = 1, .world = mat_identity()};
    camera_t camera = {
        .node = {.slot = 1, .generation = 1}, .follow = NN_REF_NONE,
        .cfg.lens = {.fov_y_rad = 1, .near_m = 0.1f, .far_m = 100}
    };
    test->pass = (render_pass_t){.scene = scene, .camera = &camera, .width_px = 100,
                                 .height_px = 100};
    test->renderer->planar.collected = false;
    bool ok = gpu_stream_redirect(test, detail.cache);
    test->pass = (render_pass_t){0};
    scene->nodes[0].detail = NULL;
    return ok;
}

static bool gpu_stream_redirect(gpu_stream_t *test, const mesh_cache_t *cache)
{
    test->motion = (mesh_lookahead_t){.horizon_s = 0.75f, .velocity_mps.z = NAN};
    if (gpu_stream_step(test, GPU_STREAM_ALLOWANCE).status != MESH_ERR_ARG)
        return false;
    test->motion.velocity_mps.z = -200;
    if (gpu_stream_step(test, GPU_STREAM_ALLOWANCE).pending)
        return false;
    test->motion.velocity_mps.z = -60;
    mesh_stream_frame_t paused = gpu_stream_step(test, 0);
    mesh_stream_frame_t started = gpu_stream_step(test, GPU_STREAM_ALLOWANCE);
    if (paused.pending || !started.pending)
        return false;
    renderer_t *renderer = test->renderer;
    renderer->planar.collected = true;
    renderer->planar.queue.history[0] = (draw_history_t){.generation = 1, .requested = 1};
    mesh_stream_frame_t canceled = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    if (!canceled.discarded || !canceled.pending || cache->used_bytes)
        return false;
    mesh_stream_frame_t trim = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    if (!trim.uploaded_bytes || !mesh_is_live(mesh_cache_get(cache, 1)) || cache->slots[0].bytes)
        return false;
    mesh_stream_frame_t fine = gpu_stream_wait(test, GPU_STREAM_ALLOWANCE);
    if (fine.uploaded_bytes != trim.uploaded_bytes || !mesh_is_live(mesh_cache_get(cache, 0)))
        return false;
    renderer->planar.queue.history[0].requested = 0;
    test->motion.horizon_s = 0;
    mesh_stream_frame_t hit = gpu_stream_step(test, GPU_STREAM_ALLOWANCE);
    return hit.status == MESH_OK && hit.evicted_bytes == trim.uploaded_bytes &&
           !hit.pending && !hit.uploaded_bytes && mesh_is_live(mesh_cache_get(cache, 0));
}

static bool gpu_stream_forecast(gpu_stream_t *test)
{
    char path[PATH_BYTES];
    if (gpu_asset_path(path, sizeof(path), "assets/ridge.obj") != GPU_OK)
        return false;
    mesh_stream_destroy(test->stream);
    const mesh_source_t files[] = {{.path = path}, {.path = path}};
    if (mesh_stream_create(&test->stream, files, 2, GPU_STREAM_ALLOWANCE) != MESH_OK)
        return false;
    test->renderer->planar.collected = false;
    test->renderer->request_slots = test->scene->count = 3;
    scene_detail_t detail[2] = {0};
    for (size_t i = 0; i < 2; ++i) {
        test->renderer->queue.history[i] = (draw_history_t){0};
        test->renderer->planar.queue.history[i] = (draw_history_t){0};
        detail[i] = (scene_detail_t){
            .count = 1, .cache = mesh_stream_cache(test->stream), .max_error_px = 1,
            .radius_m = 16, .levels = {{.slot = i, .error_m = 2}}
        };
        vec3_t position = vec_make(i ? -4.6f : -3.2f, 0, -8);
        test->scene->nodes[i] = (scene_node_t){
            .occupied = true, .visible = true, .generation = 1, .texture.id = 1,
            .mesh = {.vao = 1, .index_count = 3, .radius_m = 1}, .detail = &detail[i],
            .world = mat_from_trs(position, vec_zero(), vec_make(0.02f, 0.02f, 0.02f))
        };
    }
    test->scene->nodes[2] = (scene_node_t){.occupied = true, .generation = 1};
    camera_t camera = {.node = {.slot = 2, .generation = 1},
                       .cfg.lens = {.fov_y_rad = 0.45f, .near_m = 0.1f, .far_m = 100}};
    render_pass_t pass = {
        .scene = test->scene, .camera = &camera, .width_px = 768, .height_px = 768
    };
    if (!gpu_stream_prepare(test, &pass))
        return false;
    test->scene->nodes[2].world = mat_rotate_y(-1);
    mesh_forecast_frame_t cut = mesh_stream_lookahead(test->stream, &pass, 200000000, 0.4f);
    return cut.status == MESH_OK && !cut.pending && !cut.prepared_bytes &&
           gpu_stream_consume(test, &pass, gpu_stream_prepare(test, &pass));
}

static size_t gpu_stream_prepare(gpu_stream_t *test, const render_pass_t *pass)
{
    draw_view_t view = {.view = mat_identity(), .height_px = pass->height_px};
    const scene_node_t *nodes = test->scene->nodes;
    if (camera_projection(pass->camera, &view.projection, 1) != CAMERA_OK ||
        draw_preview_level(&nodes[0], &view) != SCENE_MAX_LODS ||
        draw_preview_level(&nodes[1], &view) != SCENE_MAX_LODS)
        return 0;
    view.view = mat_rotate_y(-0.2f);
    if (draw_preview_level(&nodes[0], &view) != 0 ||
        draw_preview_level(&nodes[1], &view) != SCENE_MAX_LODS)
        return 0;
    uint64_t start = host_ticks_ns();
    for (uint64_t i = 0; i < 100000 && host_ticks_ns() - start < GPU_STREAM_TIMEOUT_NS; ++i) {
        test->scene->nodes[2].world = mat_rotate_y((float)i * 0.000001f);
        mesh_stream_frame_t idle = mesh_stream_step(test->stream, test->renderer,
                                                    test->scene, GPU_STREAM_ALLOWANCE);
        if (idle.status != MESH_OK || idle.pending || idle.uploaded_bytes)
            return 0;
        mesh_forecast_frame_t hint = mesh_stream_lookahead(test->stream, pass, i * 1000, 0.4f);
        if (hint.status != MESH_OK || mesh_stream_cache(test->stream)->used_bytes)
            return 0;
        if (!hint.pending && hint.prepared_bytes)
            return hint.prepared_bytes;
    }
    return 0;
}

static bool gpu_stream_consume(gpu_stream_t *test, const render_pass_t *pass, size_t prepared)
{
    renderer_t *renderer = test->renderer;
    if (!prepared || renderer->queue.history[0].generation || renderer->queue.history[1].generation)
        return false;
    renderer->planar.collected = true;
    renderer->planar.queue.history[0] = (draw_history_t){.generation = 1, .requested = 0};
    renderer->queue.history[1] = (draw_history_t){.generation = 1, .requested = 0};
    mesh_stream_t *stream = test->stream;
    mesh_stream_frame_t idle = mesh_stream_step(stream, renderer, test->scene, 0);
    if (idle.status != MESH_OK || idle.pending || idle.uploaded_bytes)
        return false;
    mesh_stream_frame_t first = mesh_stream_step(stream, renderer, test->scene, prepared);
    const mesh_cache_t *cache = mesh_stream_cache(stream);
    if (first.status != MESH_OK || first.pending || first.uploaded_bytes * 2 != prepared ||
        !mesh_is_live(mesh_cache_get(cache, 0)) || mesh_is_live(mesh_cache_get(cache, 1)))
        return false;
    mesh_forecast_frame_t next = mesh_stream_lookahead(stream, pass, 200000000, 0.4f);
    if (next.status != MESH_OK || next.pending || next.prepared_bytes != prepared / 2)
        return false;
    mesh_stream_frame_t second = mesh_stream_step(stream, renderer, test->scene, prepared);
    return second.status == MESH_OK && !second.pending && second.uploaded_bytes == prepared / 2 &&
           mesh_is_live(mesh_cache_get(cache, 1)) && cache->used_bytes == prepared;
}
