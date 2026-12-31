#ifndef NN_RENDER_TRACE_H
#define NN_RENDER_TRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/id.h"

enum { RENDER_TRACE_DRAWS = 64, RENDER_TRACE_PROGRAMS = 16 };

typedef enum {
    RENDER_TRACE_MESH,
    RENDER_TRACE_MIRROR,
    RENDER_TRACE_SHADOW,
    RENDER_TRACE_INSTANCES,
    RENDER_TRACE_CROWD,
    RENDER_TRACE_SKY,
    RENDER_TRACE_LINES,
    RENDER_TRACE_POST,
    RENDER_TRACE_MOTION,
    RENDER_TRACE_PARTICLES
} render_trace_kind_t;

/* Frame and draw numbers start at one. A zero draw means no sample. An absent node
 * identifies work outside the scene graph. GPU results always keep the source draw. */
typedef struct {
    uint64_t frame;
    uint64_t draw;
    nn_ref_t node;
    uint32_t program;
    uint32_t vao;
    render_trace_kind_t kind;
    uint64_t stream_bytes;
    uint64_t submit_ns;
    uint64_t gpu_ns;
} render_trace_draw_t;

/* GPU time is a sum over sampled draws only. Divide by gpu_samples, never by draws. */
typedef struct {
    uint32_t program;
    uint64_t draws;
    uint64_t submit_ns;
    uint64_t stream_bytes;
    uint64_t gpu_samples;
    uint64_t gpu_ns;
} render_trace_program_t;

/* Set enabled after render_init. Set cpu_only when another profiler owns the timer.
 * Set reset to clear peaks and program totals on the next view. Other fields are
 * read-only. The draw list covers the first count submissions of the latest view. */
typedef struct {
    bool enabled;
    bool cpu_only;
    bool reset;
    uint64_t frame;
    render_trace_draw_t draws[RENDER_TRACE_DRAWS];
    size_t count;
    uint64_t omitted;
    render_trace_program_t programs[RENDER_TRACE_PROGRAMS];
    size_t program_count;
    uint64_t ungrouped_draws;
    render_trace_draw_t worst_submit;
    render_trace_draw_t largest_stream;
    render_trace_draw_t worst_gpu;
    render_trace_draw_t completed; /* Zero draw unless a result arrived in this view. */
    /* Private scheduling state. At most one pending GPU sample per renderer. */
    render_trace_draw_t pending;
    render_trace_draw_t current;
    uint32_t bound_program;
    uint64_t next_draw;
    size_t short_views;
    uint64_t started_ns;
    bool sample_gpu;
    bool measuring;
} render_trace_t;

#ifdef NN3D_DRAW_TRACE
/* Print CPU, stream and sampled GPU peaks to stdout without resetting the trace.
 * Passing NULL does nothing. */
void render_trace_print(const render_trace_t *trace);
#endif

#endif /* NN_RENDER_TRACE_H */
