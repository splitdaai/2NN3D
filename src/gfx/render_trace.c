/* Tracks submission costs, rotating a single non-blocking GPU query across draws. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

#include "nn3d/host.h"
#include "render_timing.h"

enum { RENDER_TRACE_SHORT_VIEWS = 4 };

/* Restart only after several eligible views cannot reach the next submission. */
static void render_trace_advance(render_trace_t *trace);

/* Identify one recorded submission by pass, program and optional scene node. */
static void render_trace_print_draw(const char *label, const render_trace_draw_t *draw,
                                    bool gpu);

/* Group a submitted draw by GL program in the borrowed trace. Overflow stays ungrouped. */
static void render_trace_group(render_trace_t *trace, const render_trace_draw_t *draw);

/* Find a matching program in the live prefix. Return NULL for an untracked name. */
static render_trace_program_t *render_trace_find(render_trace_t *trace, uint32_t program);

/* Attribute the newly available device interval to the original submission. */
static void render_trace_complete(render_trace_t *trace, uint64_t elapsed_ns);

/* Begin a sample only on the chosen draw, while the renderer owns an idle timer. */
static bool render_trace_measure(renderer_t *renderer, uint64_t draw);

void render_trace_print(const render_trace_t *trace)
{
    if (!trace)
        return;
    render_trace_print_draw("peak CPU submit", &trace->worst_submit, false);
    render_trace_print_draw("largest stream", &trace->largest_stream, false);
    if (trace->worst_gpu.draw)
        render_trace_print_draw("peak sampled GPU", &trace->worst_gpu, true);
    else
        puts("profile GPU unavailable or pending");
}

void render_trace_frame(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass);
    render_trace_t *trace = &renderer->trace;
    render_timer_t *timer = &renderer->trace_timer;
    if (trace->reset) {
        trace->reset = false;
        trace->program_count = 0;
        trace->ungrouped_draws = 0;
        trace->worst_submit = (render_trace_draw_t){0};
        trace->largest_stream = (render_trace_draw_t){0};
        trace->worst_gpu = (render_trace_draw_t){0};
        if (timer->pending)
            timer->discard_pending = true;
    }
    render_trace_advance(trace);
    trace->frame++;
    trace->count = 0;
    trace->omitted = 0;
    trace->completed = (render_trace_draw_t){0};
    trace->sample_gpu = trace->enabled && !trace->cpu_only &&
                        !pass->measure_gpu && !pass->measure_stages;
    if (!timer->pending)
        return;
    if (!trace->sample_gpu) {
        timer->discard_pending = true;
        return;
    }
    if (render_timer_poll(renderer, timer))
        render_trace_complete(trace, timer->last_ns);
}

void render_trace_begin(renderer_t *renderer, render_trace_kind_t kind, uint32_t vao,
                        nn_ref_t node)
{
    assert(renderer != NULL);
    render_trace_t *trace = &renderer->trace;
    if (!trace->enabled)
        return;
    assert(!trace->measuring && trace->bound_program);
    trace->current = (render_trace_draw_t){
        .draw = renderer->stats.draw_calls + 1, .frame = trace->frame, .node = node,
        .program = trace->bound_program, .vao = vao, .kind = kind,
        .stream_bytes = renderer->stats.stream_bytes
    };
    trace->measuring = render_trace_measure(renderer, renderer->stats.draw_calls);
    trace->started_ns = host_ticks_ns();
}

void render_trace_end(renderer_t *renderer)
{
    assert(renderer != NULL);
    render_trace_t *trace = &renderer->trace;
    if (!trace->enabled)
        return;
    uint64_t end = host_ticks_ns();
    render_trace_draw_t draw = trace->current;
    assert(draw.draw && end >= trace->started_ns);
    draw.submit_ns = end - trace->started_ns;
    draw.stream_bytes = renderer->stats.stream_bytes - draw.stream_bytes;
    if (trace->measuring) {
        render_timer_end(&renderer->trace_timer);
        trace->measuring = false;
        trace->pending = draw;
        trace->next_draw = draw.draw;
    }
    if (trace->count < RENDER_TRACE_DRAWS)
        trace->draws[trace->count++] = draw;
    else
        trace->omitted++;
    if (!trace->worst_submit.draw || draw.submit_ns > trace->worst_submit.submit_ns)
        trace->worst_submit = draw;
    if (draw.stream_bytes > trace->largest_stream.stream_bytes)
        trace->largest_stream = draw;
    render_trace_group(trace, &draw);
}

static void render_trace_advance(render_trace_t *trace)
{
    assert(trace && trace->short_views < RENDER_TRACE_SHORT_VIEWS);
    if (!trace->sample_gpu)
        return;
    /* A sampled view reached its target even if it ended at that very draw.
     * Draws beyond the stored prefix are still eligible for sampling. */
    if (trace->pending.frame == trace->frame || trace->next_draw < trace->count + trace->omitted) {
        trace->short_views = 0;
        return;
    }
    if (++trace->short_views == RENDER_TRACE_SHORT_VIEWS) {
        trace->next_draw = 0;
        trace->short_views = 0;
    }
}

static void render_trace_print_draw(const char *label, const render_trace_draw_t *draw,
                                    bool gpu)
{
    static const char *const kinds[] = {
        [RENDER_TRACE_MESH] = "mesh", [RENDER_TRACE_MIRROR] = "mirror",
        [RENDER_TRACE_SHADOW] = "shadow", [RENDER_TRACE_INSTANCES] = "instances",
        [RENDER_TRACE_CROWD] = "crowd", [RENDER_TRACE_SKY] = "sky",
        [RENDER_TRACE_LINES] = "lines", [RENDER_TRACE_POST] = "post",
        [RENDER_TRACE_MOTION] = "motion", [RENDER_TRACE_PARTICLES] = "particles"
    };
    assert(label && draw);
    if (!draw->draw || (size_t)draw->kind >= sizeof(kinds) / sizeof(kinds[0]))
        return;
    assert(kinds[draw->kind] != NULL);
    printf("profile %s frame=%" PRIu64 " draw=%" PRIu64 " %s program=%" PRIu32
           " vao=%" PRIu32, label, draw->frame, draw->draw, kinds[draw->kind],
           draw->program, draw->vao);
    if (!nn_ref_is_none(draw->node))
        printf(" node=%zu generation=%" PRIu64, draw->node.slot, draw->node.generation);
    printf(" cpu_ns=%" PRIu64 " streamed=%" PRIu64, draw->submit_ns, draw->stream_bytes);
    if (gpu)
        printf(" gpu_ns=%" PRIu64, draw->gpu_ns);
    putchar('\n');
}

static void render_trace_group(render_trace_t *trace, const render_trace_draw_t *draw)
{
    assert(trace && draw && draw->program);
    render_trace_program_t *group = render_trace_find(trace, draw->program);
    if (!group) {
        if (trace->program_count == RENDER_TRACE_PROGRAMS) {
            trace->ungrouped_draws++;
            return;
        }
        group = &trace->programs[trace->program_count++];
        *group = (render_trace_program_t){.program = draw->program};
    }
    group->draws++;
    group->submit_ns += draw->submit_ns;
    group->stream_bytes += draw->stream_bytes;
}

static render_trace_program_t *render_trace_find(render_trace_t *trace, uint32_t program)
{
    assert(trace && trace->program_count <= RENDER_TRACE_PROGRAMS);
    for (size_t i = 0; i < trace->program_count; ++i) {
        if (trace->programs[i].program == program)
            return &trace->programs[i];
    }
    return NULL;
}

static void render_trace_complete(render_trace_t *trace, uint64_t elapsed_ns)
{
    assert(trace && trace->pending.draw && trace->pending.frame < trace->frame);
    trace->completed = trace->pending;
    trace->completed.gpu_ns = elapsed_ns;
    if (!trace->worst_gpu.draw || elapsed_ns > trace->worst_gpu.gpu_ns)
        trace->worst_gpu = trace->completed;
    render_trace_program_t *group = render_trace_find(trace, trace->completed.program);
    if (group) {
        group->gpu_samples++;
        group->gpu_ns += elapsed_ns;
    }
}

static bool render_trace_measure(renderer_t *renderer, uint64_t draw)
{
    assert(renderer != NULL);
    const render_trace_t *trace = &renderer->trace;
    if (!trace->sample_gpu || renderer->trace_timer.pending || draw != trace->next_draw)
        return false;
    perf_stage_t unused = {0};
    return render_measure_begin(renderer, &renderer->trace_timer, &unused);
}
