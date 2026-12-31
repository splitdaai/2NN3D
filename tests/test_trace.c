/* Exercise the real draw rotation with a clock and timer that need no GPU. */
#include "nn3d/host.h"
#include "../src/gfx/render_timing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LONG_VIEW = 100, RECOVERY_VIEWS = 8 };

/* Submit a view of identical meshes and return the previous query's result. */
static const render_trace_draw_t *trace_view(renderer_t *renderer, size_t draws);

/* Require the entire long view in order, then a restart when it stops appearing. */
static bool trace_rotation(renderer_t *renderer, size_t period, size_t short_draws);

/* Advance the monotonic test clock by one nanosecond per call. */
uint64_t host_ticks_ns(void)
{
    static uint64_t ticks;
    return ++ticks;
}

/* Accept one query only when the borrowed test timer is idle. */
bool render_measure_begin(renderer_t *renderer, render_timer_t *timer, perf_stage_t *sample)
{
    return renderer && sample && !timer->pending;
}

/* Make the completed interval available to the next poll. */
void render_timer_end(render_timer_t *timer)
{
    timer->pending = true;
}

/* Consume the pending interval once and honour discard requests. */
bool render_timer_poll(renderer_t *renderer, render_timer_t *timer)
{
    bool ready = renderer && timer->pending && !timer->discard_pending;
    timer->pending = false;
    timer->discard_pending = false;
    timer->last_ns = 1;
    return ready;
}

int main(void)
{
    renderer_t *renderer = malloc(sizeof(*renderer));
    if (!renderer)
        return EXIT_FAILURE;
    bool ok = trace_rotation(renderer, 1, 100) && trace_rotation(renderer, 2, 3) &&
              trace_rotation(renderer, 4, 40);
    free(renderer);
    if (!ok) {
        fputs("FAIL draw trace rotation or recovery\n", stderr);
        return EXIT_FAILURE;
    }
    puts("PASS draw trace rotation and recovery");
    return EXIT_SUCCESS;
}

static const render_trace_draw_t *trace_view(renderer_t *renderer, size_t draws)
{
    render_pass_t pass = {0};
    renderer->stats.draw_calls = 0;
    render_trace_frame(renderer, &pass);
    for (size_t i = 0; i < draws; ++i) {
        render_trace_begin(renderer, RENDER_TRACE_MESH, 1, NN_REF_NONE);
        render_trace_end(renderer);
        ++renderer->stats.draw_calls;
    }
    return &renderer->trace.completed;
}

static bool trace_rotation(renderer_t *renderer, size_t period, size_t short_draws)
{
    memset(renderer, 0, sizeof(*renderer));
    renderer->trace.enabled = true;
    renderer->trace.bound_program = 1;
    size_t seen = 0;
    for (size_t view = 0; view <= LONG_VIEW * period; ++view) {
        size_t draws = view % period == 0 ? LONG_VIEW : short_draws;
        const render_trace_draw_t *sample = trace_view(renderer, draws);
        if (!sample->draw)
            continue;
        if (sample->frame != view || sample->draw != seen + 1 || !sample->gpu_ns)
            return false;
        if (++seen == LONG_VIEW)
            break;
    }
    if (seen != LONG_VIEW)
        return false;
    for (size_t view = 0; view < RECOVERY_VIEWS; ++view) {
        const render_trace_draw_t *sample = trace_view(renderer, short_draws);
        if (sample->draw)
            return sample->draw == 1;
    }
    return false;
}
