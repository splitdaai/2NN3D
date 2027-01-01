/* mesh_stream.c: collect visibility hints and publish complete pages between draws. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../core/mesh_stream_internal.h"
#include "mesh_forecast.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/mesh_stream.h"

struct mesh_stream {
    mesh_cache_t cache;
    mesh_worker_t *worker;
    mesh_forecast_t *forecast;
    mesh_page_t *pages;
    size_t active;
    bool canceled;
};

/* The optional view is borrowed just for this step. */
typedef struct {
    const scene_t *scene;
    const draw_view_t *future;
    size_t upload_bytes;
} mesh_step_t;

/* Apply demand before optional predictions. Reject missing stream, renderer or scene. */
static mesh_stream_frame_t mesh_stream_service(mesh_stream_t *stream, const renderer_t *renderer,
                                               mesh_step_t step);

/* Copy descriptors, including both strings, so jobs never borrow a scene or asset path. */
static mesh_status_t mesh_stream_copy(mesh_page_t *pages, const mesh_source_t *sources,
                                      size_t count);

/* Gather this frame's finest requests from all nodes using this cache. */
static mesh_status_t mesh_stream_collect(mesh_stream_t *stream, const renderer_t *renderer,
                                         const scene_t *scene);

/* Retire unused GPU pages and suppress any obsolete in-flight result until consumed. */
static size_t mesh_stream_retire(mesh_stream_t *stream);

/* Dispatch one eligible missing page, in ascending slot priority. */
static void mesh_stream_dispatch(mesh_stream_t *stream, size_t budget,
                                 mesh_stream_frame_t *frame);

/* Use prepared pages only for actual demand with an upload still available. */
static void mesh_stream_start(mesh_stream_t *stream, size_t budget, mesh_stream_frame_t *frame);

/* Consume a ready result without waiting for the worker. Always release CPU ownership. */
static void mesh_stream_complete(mesh_stream_t *stream, size_t budget, mesh_stream_frame_t *frame);

/* Validate the complete payload against the current view before issuing any device call. */
static mesh_status_t mesh_stream_publish(mesh_stream_t *stream, const mesh_cpu_t *cpu,
                                         size_t budget);

mesh_status_t mesh_stream_create(mesh_stream_t **out, const mesh_source_t *sources,
                                  size_t count, size_t resident_bytes)
{
    if (!out)
        return MESH_ERR_ARG;
    *out = NULL;
    if (!sources || !count || !resident_bytes)
        return MESH_ERR_ARG;
    if (count > SIZE_MAX / sizeof(mesh_page_t) || count > SIZE_MAX / sizeof(mesh_slot_t))
        return MESH_ERR_LIMIT;
    mesh_stream_t *stream = calloc(1, sizeof(*stream));
    if (!stream)
        return MESH_ERR_ALLOC;
    stream->active = SIZE_MAX;
    stream->pages = calloc(count, sizeof(*stream->pages));
    mesh_slot_t *slots = calloc(count, sizeof(*slots));
    mesh_status_t status = MESH_ERR_ALLOC;
    if (slots)
        status = mesh_cache_init(&stream->cache, slots, count, resident_bytes);
    if (status == MESH_OK)
        status = mesh_stream_copy(stream->pages, sources, count);
    if (status == MESH_OK) {
        stream->worker = mesh_worker_create();
        if (!stream->worker)
            status = MESH_ERR_WORKER;
    }
    if (status != MESH_OK) {
        mesh_stream_destroy(stream);
        return status;
    }
    *out = stream;
    return MESH_OK;
}

const mesh_cache_t *mesh_stream_cache(const mesh_stream_t *stream)
{
    return stream ? &stream->cache : NULL;
}

mesh_stream_frame_t mesh_stream_step(mesh_stream_t *stream, const renderer_t *renderer,
                                      const scene_t *scene, size_t upload_bytes)
{
    mesh_step_t step = {.scene = scene, .upload_bytes = upload_bytes};
    return mesh_stream_service(stream, renderer, step);
}

mesh_stream_frame_t mesh_stream_step_ahead(mesh_stream_t *stream, const renderer_t *renderer,
                                           const render_pass_t *pass, mesh_lookahead_t motion)
{
    mesh_stream_frame_t invalid = {.status = MESH_ERR_ARG};
    vec3_t velocity = motion.velocity_mps;
    if (!stream || !renderer || !pass || !pass->scene || !pass->camera ||
        pass->scene->count > SCENE_MAX_NODES || pass->width_px <= 0 || pass->height_px <= 0 ||
        !isfinite(velocity.x) || !isfinite(velocity.y) || !isfinite(velocity.z) ||
        !isfinite(motion.horizon_s) || motion.horizon_s < 0 || motion.horizon_s > 1)
        return invalid;
    vec3_t offset = vec_scale(velocity, -motion.horizon_s);
    double displacement = hypot(hypot(offset.x, offset.y), offset.z);
    if (displacement == 0 || displacement > pass->camera->cfg.lens.far_m)
        return mesh_stream_step(stream, renderer, pass->scene, motion.upload_bytes);
    draw_view_t future = {.height_px = pass->height_px};
    float aspect = (float)pass->width_px / (float)pass->height_px;
    if (camera_view(pass->camera, pass->scene, &future.view) != CAMERA_OK ||
        camera_projection(pass->camera, &future.projection, aspect) != CAMERA_OK)
        return invalid;
    future.view = mat_mul(future.view, mat_translate(offset));
    mesh_step_t step = {
        .scene = pass->scene, .future = &future, .upload_bytes = motion.upload_bytes
    };
    return mesh_stream_service(stream, renderer, step);
}

mesh_forecast_frame_t mesh_stream_lookahead(mesh_stream_t *stream, const render_pass_t *pass,
                                            uint64_t now_ns, float horizon_s)
{
    if (!stream || !pass || !pass->scene || !pass->camera ||
        pass->scene->count > SCENE_MAX_NODES || pass->height_px <= 0 || pass->width_px <= 0)
        return (mesh_forecast_frame_t){.status = MESH_ERR_ARG};
    if (!stream->forecast) {
        mesh_status_t status = mesh_forecast_create(&stream->forecast, &stream->cache,
                                                     stream->pages);
        if (status != MESH_OK)
            return (mesh_forecast_frame_t){.status = status};
    }
    return mesh_forecast_step(stream->forecast, pass, now_ns, horizon_s);
}

void mesh_stream_destroy(mesh_stream_t *stream)
{
    if (!stream)
        return;
    mesh_forecast_destroy(stream->forecast);
    mesh_worker_destroy(stream->worker);
    for (size_t i = 0; i < stream->cache.count; ++i) {
        mesh_t old = mesh_cache_evict(&stream->cache, i);
        if (mesh_is_live(old))
            mesh_deinit(&old);
    }
    free(stream->cache.slots);
    free(stream->pages);
    free(stream);
}

static mesh_stream_frame_t mesh_stream_service(mesh_stream_t *stream, const renderer_t *renderer,
                                               mesh_step_t step)
{
    mesh_stream_frame_t frame = {.status = MESH_ERR_ARG};
    if (!stream || !renderer || !step.scene || step.scene->count > SCENE_MAX_NODES)
        return frame;
    frame.status = mesh_stream_collect(stream, renderer, step.scene);
    if (frame.status != MESH_OK)
        return frame;
    if (step.future)
        mesh_page_predict(stream->pages, &stream->cache, step.scene, step.future);
    frame.evicted_bytes = mesh_stream_retire(stream);
    if (stream->active != SIZE_MAX)
        mesh_stream_complete(stream, step.upload_bytes, &frame);
    if (stream->active == SIZE_MAX && step.upload_bytes)
        mesh_stream_dispatch(stream, step.upload_bytes, &frame);
    frame.pending = stream->active != SIZE_MAX;
    return frame;
}

static mesh_status_t mesh_stream_copy(mesh_page_t *pages, const mesh_source_t *sources,
                                      size_t count)
{
    if (!pages)
        return MESH_ERR_ALLOC;
    for (size_t i = 0; i < count; ++i) {
        const char *path = sources[i].path;
        const char *key = sources[i].key;
        if (!path || !*path || (key && !*key))
            return MESH_ERR_ARG;
        mesh_file_t *file = &pages[i].file;
        if (strlen(path) >= sizeof(file->path) || (key && strlen(key) >= sizeof(file->key)))
            return MESH_ERR_LIMIT;
        memcpy(file->path, path, strlen(path) + 1);
        if (key)
            memcpy(file->key, key, strlen(key) + 1);
    }
    return MESH_OK;
}

static mesh_status_t mesh_stream_collect(mesh_stream_t *stream, const renderer_t *renderer,
                                         const scene_t *scene)
{
    assert(stream && renderer && scene);
    for (size_t i = 0; i < stream->cache.count; ++i) {
        stream->pages[i].wanted = false;
        stream->pages[i].keep = false;
    }
    for (size_t i = 0; i < scene->count; ++i) {
        const scene_node_t *node = &scene->nodes[i];
        if (!node->occupied || !node->detail || node->detail->cache != &stream->cache)
            continue;
        nn_ref_t ref = {.slot = i, .generation = node->generation};
        size_t level = render_requested_level(renderer, ref);
        mesh_status_t status = mesh_page_request(stream->pages, node->detail, level);
        if (status != MESH_OK)
            return status;
    }
    return MESH_OK;
}

static size_t mesh_stream_retire(mesh_stream_t *stream)
{
    assert(stream);
    mesh_cache_t *cache = &stream->cache;
    size_t previous = cache->used_bytes;
    for (size_t i = 0; i < cache->count; ++i) {
        mesh_page_t *page = &stream->pages[i];
        if (!page->wanted) {
            page->predicted = false;
            page->failed = false;
            if (stream->active == i && !stream->canceled) {
                stream->canceled = true;
                mesh_worker_cancel(stream->worker);
            }
        }
        if (!page->keep && cache->slots[i].bytes) {
            mesh_t old = mesh_cache_evict(cache, i);
            mesh_deinit(&old);
        }
    }
    return previous - cache->used_bytes;
}

static void mesh_stream_dispatch(mesh_stream_t *stream, size_t budget,
                                 mesh_stream_frame_t *frame)
{
    assert(stream && stream->active == SIZE_MAX);
    const mesh_cache_t *cache = &stream->cache;
    size_t available = cache->budget_bytes - cache->used_bytes;
    for (size_t i = 0; i < cache->count; ++i) {
        mesh_page_t *page = &stream->pages[i];
        if (!page->wanted || page->failed || cache->slots[i].bytes ||
            page->needed_bytes > budget || page->needed_bytes > available)
            continue;
        stream->active = i;
        stream->canceled = false;
        mesh_stream_start(stream, budget, frame);
        return;
    }
}

static void mesh_stream_start(mesh_stream_t *stream, size_t budget, mesh_stream_frame_t *frame)
{
    assert(stream && frame);
    assert(stream->active < stream->cache.count);
    mesh_page_t *page = &stream->pages[stream->active];
    mesh_cpu_t cpu = {0};
    bool used = frame->uploaded_bytes || frame->status != MESH_OK;
    if (page->predicted ||
        !mesh_forecast_take(stream->forecast, used ? NULL : &cpu, stream->active)) {
        mesh_worker_submit(stream->worker, &page->file);
        return;
    }
    if (used) {
        stream->active = SIZE_MAX;
        return;
    }
    frame->status = mesh_stream_publish(stream, &cpu, budget);
    if (frame->status == MESH_OK)
        frame->uploaded_bytes = page->needed_bytes;
    page->failed = frame->status != MESH_OK && frame->status != MESH_ERR_LIMIT;
    mesh_cpu_deinit(&cpu);
    stream->active = SIZE_MAX;
}

static void mesh_stream_complete(mesh_stream_t *stream, size_t budget, mesh_stream_frame_t *frame)
{
    assert(stream && stream->active < stream->cache.count && frame);
    mesh_page_t *page = &stream->pages[stream->active];
    mesh_cpu_t cpu = {0};
    mesh_status_t status = MESH_OK;
    if (!mesh_worker_take(stream->worker, &cpu, &status))
        return;
    /* The latch survives a cancel and re-request of the same slot before completion. */
    if (stream->canceled) {
        frame->discarded = true;
    } else {
        bool decoded = status == MESH_OK;
        if (decoded) {
            status = mesh_stream_publish(stream, &cpu, budget);
            if (status == MESH_OK)
                frame->uploaded_bytes = page->needed_bytes;
        }
        frame->status = status;
        page->failed = !decoded || (status != MESH_OK && status != MESH_ERR_LIMIT);
    }
    mesh_cpu_deinit(&cpu);
    stream->active = SIZE_MAX;
}

static mesh_status_t mesh_stream_publish(mesh_stream_t *stream, const mesh_cpu_t *cpu,
                                         size_t budget)
{
    assert(stream && cpu && stream->active < stream->cache.count);
    mesh_page_t *page = &stream->pages[stream->active];
    mesh_cache_t *cache = &stream->cache;
    size_t indices = cpu->index_count * sizeof(*cpu->indices);
    size_t bytes = cpu->vertex_count * sizeof(*cpu->vertices) + indices;
    page->needed_bytes = bytes;
    if (bytes > budget || bytes > cache->budget_bytes - cache->used_bytes)
        return MESH_ERR_LIMIT;
    float radius = mesh_radius(cpu);
    if (!isfinite(radius) || radius > page->radius_m)
        return MESH_ERR_PARSE;
    mesh_t mesh = {0};
    mesh_status_t status = mesh_upload(&mesh, cpu);
    if (status != MESH_OK)
        return status;
    if (render_device_is_ok())
        status = mesh_cache_admit(cache, stream->active, mesh, bytes);
    else
        status = MESH_ERR_GL;
    if (status != MESH_OK)
        mesh_deinit(&mesh);
    return status;
}
