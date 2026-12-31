#ifndef NN_RENDER_TIMING_H
#define NN_RENDER_TIMING_H

#include "nn3d/render.h"

/* Polls the previous query once. Starts a new one only if supported and idle.
 * Returns true if the caller must end it, including on an unsuccessful render. */
bool render_timer_begin(renderer_t *renderer);

/* One asynchronous query interval. Return the last completed result without waiting. */
bool render_measure_begin(renderer_t *renderer, render_timer_t *timer, perf_stage_t *sample);

/* Ends the interval started by render_timer_begin without waiting for its result. */
void render_timer_end(render_timer_t *timer);

/* Releases any allocated query while its owning context is current. */
void render_timer_deinit(render_timer_t *timer);

/* Discard pending intervals on WebGL disjoint. Return true only for a new result. */
bool render_timer_poll(renderer_t *renderer, render_timer_t *timer);

#ifdef NN3D_DRAW_TRACE
/* Rotate a single query across submissions on the borrowed renderer. Never nest timers. */
void render_trace_frame(renderer_t *renderer, const render_pass_t *pass);

/* Mark the next submitted draw. Copy IDs by value without retaining scene pointers. */
void render_trace_begin(renderer_t *renderer, render_trace_kind_t kind, uint32_t vao,
                        nn_ref_t node);

/* Close the active interval after the GL draw, including any streamed bytes. */
void render_trace_end(renderer_t *renderer);
#endif

#endif /* NN_RENDER_TIMING_H */
