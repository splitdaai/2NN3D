#ifndef NN_INDIRECT_H
#define NN_INDIRECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/vec.h"

/* Stringified into the fragment shader. All distances are world metres. */
#define INDIRECT_MAX_SPHERES 8
#define INDIRECT_GRID_SIDE 3
#define INDIRECT_CHANNELS 3
enum {
    INDIRECT_PROBES = INDIRECT_GRID_SIDE * INDIRECT_GRID_SIDE * INDIRECT_GRID_SIDE,
    INDIRECT_ROWS = INDIRECT_PROBES * INDIRECT_CHANNELS,
    INDIRECT_TERMS = 4,
    INDIRECT_COEFFICIENTS = INDIRECT_ROWS * INDIRECT_TERMS
};

typedef enum {
    INDIRECT_OK = 0,
    INDIRECT_ERR_ARG = -1
} indirect_status_t;

/* Opaque sphere, independent of meshes and physics. Linear RGB albedo in [0,1].
 * Emission and bake sun channels in [0,65504]. Coordinate magnitudes and radii
 * at most 1,000,000 m. Radii and probe spacing at least 0.01 m. */
typedef struct {
    vec3_t center;
    float radius_m;
    vec3_t albedo;
    vec3_t emission;
} indirect_sphere_t;

typedef struct {
    size_t count;
    indirect_sphere_t spheres[INDIRECT_MAX_SPHERES];
} indirect_scene_t;

typedef struct {
    vec3_t center;
    float spacing_m;
    vec3_t light_dir; /* Direction of incoming sunlight. Zero disables direct light. */
    vec3_t sun;
} indirect_bake_t;

/* Caller-owned snapshot. Per probe, three RGB rows of (mean, x, y, z).
 * X varies fastest, then Y, then Z. Treat as immutable until the next bake. */
typedef struct {
    vec3_t center;
    float spacing_m;
    float coefficients[INDIRECT_COEFFICIENTS];
} indirect_field_t;

/* Strengths are independent, finite and in [0,1]. Only baked needs a field.
 * live and reflection share the current spheres. They may differ from the bake input. */
typedef struct {
    float baked;
    float live;
    float reflection;
    const indirect_field_t *field;
    indirect_scene_t scene;
} indirect_t;

/* Trace the nearest proxy along a fixed set of directions from every probe.
 * Invalid inputs return INDIRECT_ERR_ARG without changing out. No retained references. */
indirect_status_t indirect_bake(indirect_field_t *out, const indirect_scene_t *scene,
                                indirect_bake_t config);

/* NULL and a zeroed configuration both disable indirect lighting. */
bool indirect_is_valid(const indirect_t *indirect);

/* Content key for cached views. Zero for disabled or invalid input. Includes enabled
 * field data and proxy values, independent of address and unused storage. Track the
 * view's ordinary environment separately for changes to the live sun. */
uint64_t indirect_revision(const indirect_t *indirect);

#endif /* NN_INDIRECT_H */
