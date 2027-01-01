#ifndef NN_RENDER_METRICS_H
#define NN_RENDER_METRICS_H

#include "gl.h"
#include "nn3d/render.h"
#include "render_timing.h"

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

#ifdef NN3D_DRAW_TRACE
/* Copy a live scene node's identity into the borrowed bindings for its submitted draws. */
void render_bind_trace(render_bindings_t *bindings, const scene_t *scene, size_t slot,
                       render_trace_kind_t kind);
#endif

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

#endif /* NN_RENDER_METRICS_H */
