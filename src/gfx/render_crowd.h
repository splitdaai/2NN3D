#ifndef NN_RENDER_CROWD_H
#define NN_RENDER_CROWD_H

#include "render_day.h"

typedef struct {
    const render_pass_t *pass;
    const render_day_view_t *day;
    mat4_t view_proj;
} render_crowd_view_t;

/* The private submit callback keeps the shader and atlas implementation
 * out of linked games that never call crowd_create. */
struct crowd {
    void (*draw)(const crowd_t *group, renderer_t *renderer, const render_crowd_view_t *view);
    mesh_t mesh;
    texture_t albedo;
    shader_t shader;
    uint32_t vao;
    uint32_t actors;
    uint32_t atlas;
    size_t count;
    uint64_t revision;
    float frames;
    float frame;
    float fog_per_m;
    render_lighting_t lighting;
    render_receiver_t shadow;
    int32_t view_proj;
    int32_t playback;
};

#endif /* NN_RENDER_CROWD_H */
