#ifndef NN_MESHLETS_H
#define NN_MESHLETS_H

#include "nn3d/mat.h"
#include "nn3d/mesh.h"

enum {
    MESHLET_TRIANGLES = 32,
    MESHLET_INDICES = MESHLET_TRIANGLES * MESH_TRIANGLE_CORNERS
};

typedef struct meshlet_set meshlet_set_t;

/* Half-open intervals into the original index buffer, in increasing submission order. */
typedef struct {
    uint32_t first;
    uint32_t end;
} meshlet_range_t;

typedef struct {
    meshlet_range_t ranges[MESHLET_MAX_DRAWS];
    size_t count;
    size_t limit;
} meshlet_runs_t;

/* Build owned bounds for a borrowed rigid triangle list. Leaves out unchanged on invalid
 * positions, indices, addressability or allocation failure. Both pointers are required. */
mesh_status_t meshlet_create(meshlet_set_t **out, const mesh_cpu_t *cpu, size_t max_draws);

/* Release bounds, accepting NULL. */
void meshlet_destroy(meshlet_set_t *set);

/* Return visible intervals for borrowed rigid bounds. Keep uncertain boxes. */
meshlet_runs_t meshlet_select(mesh_t mesh, mat4_t clip);

#endif /* NN_MESHLETS_H */
