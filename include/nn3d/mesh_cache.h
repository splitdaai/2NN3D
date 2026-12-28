#ifndef NN_MESH_CACHE_H
#define NN_MESH_CACHE_H

#include "nn3d/mesh.h"

/* One stable index per independently loadable mesh. No file or device ownership. */
typedef struct {
    mesh_t mesh;
    size_t bytes;
} mesh_slot_t;

/* Shared by any number of detail tables. Keep the caller's storage and resident meshes
 * alive until eviction. Change residency only between frames, after all views finish. */
typedef struct {
    mesh_slot_t *slots;
    size_t count;
    size_t budget_bytes;
    size_t used_bytes;
} mesh_cache_t;

/* Clear the required nonempty slot array. Zero budget admits no optional meshes. */
mesh_status_t mesh_cache_init(mesh_cache_t *cache, mesh_slot_t *slots, size_t count,
                              size_t budget_bytes);

/* Borrow a live mesh in an empty slot. Charge its caller-supplied positive payload size.
 * MESH_ERR_LIMIT means over budget. Bad arguments or an occupied slot give MESH_ERR_ARG.
 * On either failure the old residents and accounting are unchanged. */
mesh_status_t mesh_cache_admit(mesh_cache_t *cache, size_t slot, mesh_t mesh, size_t bytes);

/* Return a borrowed handle, or an empty mesh for an invalid or absent slot. */
mesh_t mesh_cache_get(const mesh_cache_t *cache, size_t slot);

/* End a borrow and return the handle for caller cleanup. Invalid or empty returns empty. */
mesh_t mesh_cache_evict(mesh_cache_t *cache, size_t slot);

#endif /* NN_MESH_CACHE_H */
