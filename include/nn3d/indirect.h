#ifndef NN_INDIRECT_H
#define NN_INDIRECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/light.h"
#include "nn3d/scene.h"

/* Stringified into the fragment shader. All distances are world metres. */
#define INDIRECT_MAX_SPHERES 8
#define INDIRECT_GRID_SIDE 3
#define INDIRECT_CHANNELS 3
enum {
    INDIRECT_MAX_LIGHTS = 4,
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
    bool attached; /* If true, center is node-local. Radius stays in world metres. */
    nn_ref_t node; /* Captured by scene_capture_ref. Missing or stale attachments are skipped. */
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

/* Input for a sweep of the grid. Resolve attached spheres before submitting.
 * Only the first light_count entries are used. Positions follow the proxy bounds,
 * color and intensity each use the bake sun range. */
typedef struct {
    indirect_bake_t grid;
    indirect_scene_t scene;
    size_t light_count;
    light_t lights[INDIRECT_MAX_LIGHTS];
} indirect_source_t;

/* Zero-initialize before use. All members are read-only to callers. The field
 * stays valid during the next sweep. Its spacing is zero until the first publish.
 * Zero the whole cache to drop both snapshots on a cut or scene reset. */
typedef struct {
    indirect_field_t field;
    indirect_field_t pending;
    indirect_source_t source;
    uint64_t key;
    size_t next_probe;
} indirect_probes_t;

/* Strengths are independent, finite and in [0,1]. Only baked needs a field.
 * live and reflection share the current spheres. They may differ from the bake input. */
typedef struct {
    float baked;
    float live;
    float reflection;
    const indirect_field_t *field;
    indirect_scene_t scene;
} indirect_t;

/* Resolve attachments against updated presentation transforms before baking or hashing.
 * render_draw does this automatically. Requires all three pointers. Preserves out on error. */
indirect_status_t indirect_resolve(const indirect_t *input, const scene_t *scene, indirect_t *out);

/* Trace the nearest world-space proxy along a fixed set of directions from every probe.
 * Invalid inputs return INDIRECT_ERR_ARG without changing out. No retained references. */
indirect_status_t indirect_bake(indirect_field_t *out, const indirect_scene_t *scene,
                                indirect_bake_t config);

/* Advance at most budget probes of one snapshot. Both pointers required. Invalid
 * input returns INDIRECT_ERR_ARG without changing the cache. A zero budget pauses.
 * New lighting is sampled at the next sweep boundary so continuous motion cannot
 * starve progress. Moving or resizing the grid discards both snapshots immediately
 * on the next nonzero budget. An unchanged finished sweep costs no ray tests. */
indirect_status_t indirect_refresh(indirect_probes_t *probes, const indirect_source_t *source,
                                   size_t budget);

/* NULL and a zeroed configuration both disable indirect lighting. */
bool indirect_is_valid(const indirect_t *indirect);

/* Content key for cached views. Zero for disabled or invalid input. Includes enabled
 * field data and proxy values, independent of address and unused storage. Track the
 * view's ordinary environment separately for changes to the live sun. */
uint64_t indirect_revision(const indirect_t *indirect);

#endif /* NN_INDIRECT_H */
