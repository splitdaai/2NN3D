#ifndef NN_SPATIAL_H
#define NN_SPATIAL_H

#include "nn3d/id.h"
#include "nn3d/vec.h"

typedef enum {
    SPATIAL_OK = 0,
    SPATIAL_ERR_ARG
} spatial_status_t;

/* Closed, finite world-space bounds. A point is a valid box. */
typedef struct {
    vec3_t low;
    vec3_t high;
} spatial_box_t;

/* Balanced box hierarchy ordered by application slot. Keep nearby items in adjacent
 * slots when possible. Overlapping subtrees can reduce pruning but never change order.
 * The caller owns the storage. Rebuild or refit after changes to the indexed objects. */
typedef struct {
    spatial_box_t *nodes;
    size_t count;
    size_t first_leaf;
} spatial_t;

enum { SPATIAL_BOXES_PER_SLOT = 2 };

/* Start with count empty slots. Capacity is in boxes and must be at least
 * SPATIAL_BOXES_PER_SLOT * count. No allocation or ownership transfer. */
spatial_status_t spatial_init(spatial_t *index, spatial_box_t *storage, size_t capacity,
                              size_t count);

/* Bound a segment swept by a box with nonnegative half extents. For a static
 * mesh or local light use equal endpoints. Round outward. Nonfinite inputs and
 * unrepresentable results leave out unchanged and require a direct scan. */
spatial_status_t spatial_bounds(spatial_box_t *out, vec3_t from, vec3_t to, vec3_t half);

/* Set one slot and refit its ancestors immediately. NULL removes it. Invalid
 * bounds or an invalid slot return SPATIAL_ERR_ARG without changing the tree. */
spatial_status_t spatial_set(spatial_t *index, size_t slot, const spatial_box_t *box);

/* Return the first occupied slot >= start intersecting query, or NN_NONE on
 * exhaustion or invalid input. Continue with hit + 1. Queries may alternate with
 * refits. Bounds are candidates only, e.g. enclose a ray segment before exact tests. */
size_t spatial_next(const spatial_t *index, spatial_box_t query, size_t start);

#endif /* NN_SPATIAL_H */
