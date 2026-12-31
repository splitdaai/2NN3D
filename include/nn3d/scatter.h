#ifndef NN_SCATTER_H
#define NN_SCATTER_H

#include "nn3d/mat.h"
#include "nn3d/terrain.h"

typedef enum {
    SCATTER_OK = 0,
    SCATTER_ERR_ARG,
    SCATTER_ERR_LIMIT
} scatter_status_t;

/* Packed transform and linear RGB. Scale is positive and uniform. The yaw is about world +Y. */
typedef struct {
    vec3_t position;
    float yaw_rad;
    float scale;
    vec3_t tint;
} instance_t;

/* Nonempty contiguous span. The sphere bounds instance origins in world space.
 * max_scale bounds the scale of every instance in this cell. */
typedef struct {
    size_t first;
    size_t count;
    vec3_t centre;
    float radius_m;
    float max_scale;
} instance_cell_t;

typedef struct {
    vec3_t point;
    float radius_m; /* Horizontal exclusion, independent of elevation. */
} scatter_exclusion_t;

/* One kind per call. density_m2 is the target number per square metre before filtering.
 * min_up and max_up are the inclusive Y components of terrain_normal, in [0, 1].
 * The number of grid positions per axis is floor(terrain width * sqrt(density_m2)).
 * cell_side groups that many positions per cell edge. Partial edge cells are allowed. */
typedef struct {
    uint32_t seed;
    size_t cell_side;
    float density_m2;
    float min_gap_m;
    float min_height_m;
    float max_height_m;
    float min_up;
    float max_up;
    float min_scale;
    float max_scale;
    vec3_t tint;
    const scatter_exclusion_t *exclusions;
    size_t exclusion_count;
} scatter_kind_t;

typedef struct {
    instance_t *instances;
    size_t capacity;
    size_t count;
    instance_cell_t *cells;
    size_t cell_capacity;
    size_t cell_count;
} scatter_buffer_t;

/* extent_m is the unscaled mesh radius plus maximum deformation. The distance
 * gate uses instance origins. Zero disables that gate. */
typedef struct {
    mat4_t view_proj;
    vec3_t eye;
    float extent_m;
    float max_distance_m;
} scatter_view_t;

/* Sample terrain mesh triangles in deterministic cell order into caller storage.
 * The kind may borrow an exclusion array for this call. Other pointers are required.
 * Returns SCATTER_ERR_ARG for invalid inputs or an infeasible minimum gap.
 * Limits the grid to 4096 per axis. Exceeding a limit or either capacity returns
 * SCATTER_ERR_LIMIT. Counts are zero on failure, storage contents then unspecified. */
scatter_status_t scatter_generate(scatter_buffer_t *out, const terrain_t *terrain,
                                  scatter_kind_t kind);

/* Test one nonempty cell conservatively. A missing view or empty cell returns false. */
bool scatter_is_visible(const scatter_view_t *view, instance_cell_t cell);

#endif /* NN_SCATTER_H */
