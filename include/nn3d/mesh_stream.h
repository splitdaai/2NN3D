#ifndef NN_MESH_STREAM_H
#define NN_MESH_STREAM_H

#include "nn3d/render.h"

typedef struct mesh_stream mesh_stream_t;

/* One independently loadable geometry page. Use a local path on desktop or a
 * same-origin URL relative to the worker on the web. A nonempty key selects
 * one OBJ in an asset pack. NULL key selects a standalone OBJ. */
typedef struct {
    const char *path;
    const char *key;
} mesh_source_t;

/* Work performed between draws, excluding driver overhead. A failed page keeps
 * the coarser drawable available. A canceled decode is discarded before upload. */
typedef struct {
    mesh_status_t status;
    size_t uploaded_bytes;
    size_t evicted_bytes;
    bool discarded;
    bool pending;
} mesh_stream_frame_t;

/* Estimate a future main view by translating the camera at constant world velocity.
 * Seconds in [0, 1]. The upload allowance includes all visible and speculative work. */
typedef struct {
    vec3_t velocity_mps;
    float horizon_s;
    size_t upload_bytes;
} mesh_lookahead_t;

/* Optional speculative work. Prepared bytes count decoded CPU payload, excluding
 * decoder scratch. Completion and allocation failures never suppress an actual request. */
typedef struct {
    mesh_status_t status;
    size_t prepared_bytes;
    bool pending;
} mesh_forecast_frame_t;

/* Create a stream on the context thread. Copies sources into slots 0..count-1.
 * Each stream starts with one demand worker and one outstanding read at most. Paths and
 * keys including terminators must fit PATH_BYTES and ASSET_PACK_KEY_BYTES.
 * The positive residency budget covers vertex and index payloads, not worker scratch.
 * On any failure *out is NULL. */
mesh_status_t mesh_stream_create(mesh_stream_t **out, const mesh_source_t *sources,
                                  size_t count, size_t resident_bytes);

/* Assign the borrowed cache to scene_detail_t.cache. Only the stream may write it.
 * Return NULL for a NULL stream. Keep the stream alive for all borrowing draws. */
const mesh_cache_t *mesh_stream_cache(const mesh_stream_t *stream);

/* After a successful render_draw, call once with that draw's presentation scene and
 * current context. Combine main and reflected requests, evict unneeded pages, upload
 * at most one complete page within upload_bytes and issue at most one new read.
 * A zero allowance pauses new reads. MESH_ERR_LIMIT retains the fallback until both
 * budgets permit the full payload. Failed files retry after leaving and returning
 * to demand. Inputs are borrowed for this call only. */
mesh_stream_frame_t mesh_stream_step(mesh_stream_t *stream, const renderer_t *renderer,
                                      const scene_t *scene, size_t upload_bytes);

/* Call instead of mesh_stream_step after drawing the borrowed pass. A missing page
 * requested by either view blocks prediction even when it exceeds a budget. Failed
 * requests do not block it. At most one additional page uses the same budgets.
 * A hint can report an error in frame.status even when all visible pages are ready.
 * Changed demand can cancel a hint. Zero motion or a displacement beyond the far
 * plane distance disables prediction for that step.
 * Invalid pass, nonfinite velocity or invalid horizon gives MESH_ERR_ARG. */
mesh_stream_frame_t mesh_stream_step_ahead(mesh_stream_t *stream, const renderer_t *renderer,
                                           const render_pass_t *pass, mesh_lookahead_t motion);

/* Optionally call once after mesh_stream_step with the same borrowed rendered pass,
 * a monotonic timestamp and horizon in (0, 0.5] seconds. Forecasts a turning camera.
 * A separate reader can stage two immutable source pages on the CPU under a separate
 * allowance equal to the GPU budget. Only actual demand can publish a staged page.
 * Invalid inputs return MESH_ERR_ARG. First use can fail to allocate or open a worker.
 * The ordinary stream remains usable on failure. */
mesh_forecast_frame_t mesh_stream_lookahead(mesh_stream_t *stream, const render_pass_t *pass,
                                            uint64_t now_ns, float horizon_s);

/* Stop all readers, discard pending work and release resident meshes on the original
 * context thread. May wait for an active native file read. Safe on NULL. */
void mesh_stream_destroy(mesh_stream_t *stream);

#endif /* NN_MESH_STREAM_H */
