#ifndef NN_GFX_RENDER_INSTANCES_H
#define NN_GFX_RENDER_INSTANCES_H

#include "render_day.h"

enum {
    INSTANCE_ROOT = 6,
    INSTANCE_SCALE = 7,
    INSTANCE_TINT = 8,
    INSTANCE_COMPONENTS = 4,
    INSTANCE_RGB = 3
};

/* Shift both streams of the bound snapshot to the same first visible instance. */
void render_tints_base(render_tints_t *tints, size_t first);

/* Check that all vertices fit the finite origin-centred bound required by the draw pass. */
bool render_positions_valid(const mesh_cpu_t *source);

/* Allocate private bindings after validating the source layout. */
render_status_t render_resident_upload(render_resident_t *resident, mesh_t mesh,
                                        const instance_t *items, size_t count);

/* A multipart mesh carries its scale and colours in the immutable vertex stream. */
bool render_is_part_pose(instance_t pose);

/* Creates the shader and streaming buffers, releasing partial results on failure. */
render_status_t render_instances_init(render_instances_t *state);

/* Lazily link the shared mesh fragment shader to the instance vertex stage. */
render_status_t render_props_init(render_instances_t *state);

/* Releases the instance handles while their context is current. */
void render_instances_deinit(render_instances_t *state);

/* Checks borrowed spans before changing the framebuffer or any GL state. */
render_status_t render_instances_validate(const render_pass_t *pass);

/* Issues visible runs with depth writes on, before the transparent queue. */
void render_instances_draw(renderer_t *renderer, const render_pass_t *pass, mat4_t view_proj,
                           const render_day_view_t *day);

#endif /* NN_GFX_RENDER_INSTANCES_H */
