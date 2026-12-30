#ifndef NN_RENDER_PARTICLES_H
#define NN_RENDER_PARTICLES_H

#include "nn3d/particle_gpu.h"
#include "nn3d/render.h"

/* Private dispatch keeps unused shader code out of statically linked games. */
typedef struct {
    void (*draw)(const particle_gpu_t *system, renderer_t *renderer, mat4_t view,
                 mat4_t projection);
} particle_ops_t;

/* Jets occupy one allocation with the program. count never exceeds capacity. */
struct particle_gpu {
    const particle_ops_t *ops;
    shader_t shader;
    int32_t model_view;
    int32_t projection;
    int32_t velocity;
    int32_t spread;
    int32_t acceleration;
    int32_t radiance;
    int32_t clock;
    size_t count;
    size_t capacity;
    particle_jet_t jets[];
};

#endif
