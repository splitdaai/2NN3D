#ifndef NN_RENDER_METRICS_H
#define NN_RENDER_METRICS_H

#include "gl.h"
#include "nn3d/render.h"

/* Zero at each pass boundary. A depth-only draw may leave the texture unused. */
typedef struct {
    uint32_t texture;
    uint32_t vao;
    const scene_repeat_t *repeat; /* Required only for procedural draws. */
    float time_s;
#ifdef NN3D_DRAW_TRACE
    render_trace_kind_t kind;
    nn_ref_t node;
#endif
} render_bindings_t;

/* A borrowed surface with the exact vertex shader transform for this view. */
typedef struct {
    texture_t texture;
    const mat4_t *clip;
} render_surface_t;

/* Draw colour using the original index buffer, selecting meshlet ranges if present. */
void render_submit_color(renderer_t *renderer, render_bindings_t *bindings, mesh_t mesh,
                         render_surface_t surface);

/* Submits one queued mesh and binds only changed state. No other VAO or albedo binds
 * may intervene while reusing bindings. A zero texture skips the albedo binding. */
void render_submit(renderer_t *renderer, render_bindings_t *bindings, mesh_t mesh,
                   texture_t texture);

/* Update the shared HUD and collider buffer while it is bound to GL_ARRAY_BUFFER. */
void render_upload_lines(renderer_t *renderer, const void *vertices, size_t bytes, GLenum usage);

/* Submits one program bind to the current context. Records the call in the active draw. */
void render_bind_program(renderer_t *renderer, shader_t shader);

/* Counts every explicit texture bind, including target setup and unbinding name zero. */
void render_bind_texture(renderer_t *renderer, GLenum target, GLuint name);

/* Counts one mesh submission. Caller supplies a live mesh that was actually drawn. */
void render_count_mesh(renderer_t *renderer, mesh_t mesh);

/* Count one instanced draw of a live mesh in the active view. Requires count > 0. */
void render_count_instances(renderer_t *renderer, mesh_t mesh, size_t count);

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

#endif /* NN_RENDER_METRICS_H */
