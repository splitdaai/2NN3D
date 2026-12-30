#ifndef NN_PARTICLE_GPU_H
#define NN_PARTICLE_GPU_H

#include <stddef.h>

#include "nn3d/mat.h"

enum { PARTICLE_GPU_LIMIT = 65536 };

typedef enum {
    PARTICLE_GPU_OK = 0,
    PARTICLE_GPU_ERR_ARG = -1,
    PARTICLE_GPU_ERR_LIMIT = -2,
    PARTICLE_GPU_ERR_ALLOC = -3,
    PARTICLE_GPU_ERR_SHADER = -4
} particle_gpu_status_t;

/* A continuous stream in the emitter's local frame. Spread adds a deterministic
 * velocity offset in [-spread, spread] on each axis. Radius is in view-space metres.
 * Radiance is linear additive RGB. The clock may be rewound or shared by several views. */
typedef struct {
    mat4_t world;
    vec3_t velocity_mps;
    vec3_t spread_mps;
    vec3_t acceleration_mps2;
    vec3_t radiance;
    float radius_m;
    float lifetime_s;
    double time_s;
    size_t count;
} particle_jet_t;

typedef struct particle_gpu particle_gpu_t;

/* Allocate room for capacity jets in the current graphics context. Supply a non-NULL
 * pointer to a NULL handle. Fails on zero capacity, limit, allocation or shader failure. */
particle_gpu_status_t particle_gpu_create(particle_gpu_t **out, size_t capacity);

/* Copy jets into a live system. Zero count accepts NULL and hides all particles.
 * Invalid jets, exceeded capacity or more than PARTICLE_GPU_LIMIT particles in total
 * leave the previous set intact. Each jet needs a positive lifetime, radius and count,
 * affine world transform, finite values and nonnegative time, spread and radiance. */
particle_gpu_status_t particle_gpu_set(particle_gpu_t *system, const particle_jet_t *jets,
                                       size_t count);

/* Release the program and storage in the owning context. NULL is safe. */
void particle_gpu_destroy(particle_gpu_t *system);

#endif
