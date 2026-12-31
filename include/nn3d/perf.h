#ifndef NN_PERF_H
#define NN_PERF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/hud.h"
#include "nn3d/prediction.h"

enum { PERF_FRAME_CAPACITY = 120 };

typedef enum {
    PERF_OK = 0,
    PERF_ERR_ARG,
    PERF_ERR_STATE,
    PERF_ERR_CAPACITY
} perf_status_t;

typedef enum {
    PERF_SIMULATE = 0,
    PERF_RENDER,
    PERF_PRESENT,
    PERF_SCOPE_COUNT
} perf_scope_t;

/* Latest completed elapsed-time samples in the stage profiler. */
typedef enum {
    PERF_BLOOM,
    PERF_OUTPUT,
    PERF_EFFECTS,
    PERF_POST_GROUPS
} perf_post_group_t;
typedef struct {
    uint64_t ns;
    bool available;
} perf_stage_t;

/* Submissions in one scene draw. GPU time is the latest completed measurement,
 * possibly from an earlier draw. Zero time is valid when gpu_available is true. */
typedef struct {
    uint64_t draw_calls;
    uint64_t triangles;
    uint64_t program_binds;
    uint64_t texture_binds;
    uint64_t gpu_ns;
    bool gpu_available;
    bool gpu_fresh; /* The cached value was collected during this draw. */
    bool gpu_supported;
    bool bloom_active; /* This draw completed the HDR pyramid, regardless of timing support. */
    bool stages_requested;
    perf_stage_t stages[PERF_POST_GROUPS];
    uint64_t instances_drawn;
    uint64_t cells_visible;
    uint64_t stream_bytes; /* Vertex and instance bytes streamed during render_draw. */
    uint64_t stream_rotations; /* Opt-in draws from a fresh or completed upload buffer. */
    uint64_t stream_fallbacks; /* Opt-in draws that required ordinary streaming instead. */
    uint64_t hud_draws;    /* Separate from draw_calls, reset by the next render_draw. */
    uint64_t hud_bytes;    /* HUD vertex bytes submitted since that render_draw. */
} perf_render_t;

typedef struct {
    uint64_t total_ns;
    uint64_t scope_ns[PERF_SCOPE_COUNT];
    size_t fixed_steps;
    perf_render_t render;
} perf_frame_t;

/* Caller-owned history. next is the next slot to replace. sorted_ns contains exactly
 * the same completed durations in ascending order. Only one scope can be open. */
typedef struct {
    perf_frame_t frames[PERF_FRAME_CAPACITY];
    uint64_t sorted_ns[PERF_FRAME_CAPACITY];
    size_t capacity;
    size_t count;
    size_t next;
    double hitch_multiple;
    perf_frame_t current;
    uint64_t start_ns;
    uint64_t last_event_ns;
    perf_scope_t scope;
    bool recording;
} perf_t;

typedef struct {
    double mean_ns;
    double median_ns;
    uint64_t p99_ns;
    uint64_t worst_ns;
    size_t hitches;
    perf_frame_t latest;
    uint64_t p95_ns;
    size_t worst_index; /* Zero-based from the oldest retained frame. Earliest tie wins. */
    perf_frame_t worst;
} perf_summary_t;

/* Initializes caller storage. Capacity is 1..PERF_FRAME_CAPACITY. The median multiplier
 * must be finite and positive. The module reads no clock and owns no heap resources. */
perf_status_t perf_init(perf_t *perf, size_t capacity, double hitch_multiple);

/* Starts an empty frame at a caller-supplied monotonic timestamp in nanoseconds.
 * An unfinished frame returns PERF_ERR_STATE. */
perf_status_t perf_frame_begin(perf_t *perf, uint64_t now_ns);

/* Starts one named CPU interval within an open frame. Overlapping scopes are rejected.
 * Repeated intervals of the same kind accumulate. Timestamps within a frame cannot regress. */
perf_status_t perf_scope_begin(perf_t *perf, perf_scope_t scope, uint64_t now_ns);

/* Closes the matching CPU interval. An invalid call leaves the open interval intact. */
perf_status_t perf_scope_end(perf_t *perf, perf_scope_t scope, uint64_t now_ns);

/* Commits a frame with no open interval. Stores its measured CPU scopes alongside its draws. */
perf_status_t perf_frame_end(perf_t *perf, uint64_t now_ns, size_t fixed_steps, perf_render_t draw);

/* Returns zeros for an empty history. Median averages the two middle durations. P95 and p99 use
 * nearest rank. Hitches strictly exceed median times the configured multiplier. */
perf_status_t perf_summarize(const perf_t *perf, perf_summary_t *out);

/* Format just the three post times in milliseconds. N/A denotes an absent result.
 * Pass HUD_MAX_CHARS + 1 bytes for all values. A short buffer returns PERF_ERR_CAPACITY.
 * Invalid arguments return PERF_ERR_ARG. Failure leaves out unchanged. */
perf_status_t perf_format_stages(char *out, size_t capacity, const perf_render_t *draw);

/* Appends five rows, plus a sixth when stage timing was requested.
 * style sets the origin and cell size.
 * The renderer supplies the colour at submission. Failure leaves batch->count unchanged. */
perf_status_t perf_build_overlay(hud_batch_t *batch, const perf_summary_t *summary,
                                 hud_text_style_t style);

/* Append prediction_sample below the frame rows and any post timings.
 * A NULL sample keeps the ordinary overlay.
 * Shows corrections/s, mean correction in game units and cumulative server repeats.
 * An absent side reads N/A. Failure restores the original batch count. */
perf_status_t perf_build_prediction_overlay(hud_batch_t *batch, const perf_summary_t *summary,
                                            const prediction_stats_t *sample,
                                            hud_text_style_t style);

#endif /* NN_PERF_H */
