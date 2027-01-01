#ifndef NN_MESH_FORECAST_H
#define NN_MESH_FORECAST_H

#include "../core/mesh_stream_internal.h"
#include "nn3d/mesh_stream.h"

typedef struct mesh_forecast mesh_forecast_t;

/* Allocate optional staging on first use. Required cache and page table outlive the result. */
mesh_status_t mesh_forecast_create(mesh_forecast_t **out, const mesh_cache_t *cache,
                                    const mesh_page_t *pages);

/* Refresh candidates from the borrowed pass without mutating the current draw queue. */
mesh_forecast_frame_t mesh_forecast_step(mesh_forecast_t *state, const render_pass_t *pass,
                                         uint64_t now_ns, float horizon_s);

/* Move a prepared decode to empty storage, or only query availability if out is NULL.
 * NULL state means no prediction. */
bool mesh_forecast_take(mesh_forecast_t *state, mesh_cpu_t *out, size_t page);

/* Stop optional reads before the stream releases its descriptors. Safe on NULL. */
void mesh_forecast_destroy(mesh_forecast_t *state);

#endif /* NN_MESH_FORECAST_H */
