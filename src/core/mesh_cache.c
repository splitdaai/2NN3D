/* mesh_cache.c: account for optional GPU mesh payloads without touching the device. */

#include <math.h>
#include <string.h>

#include "nn3d/mesh_cache.h"

mesh_status_t mesh_cache_init(mesh_cache_t *cache, mesh_slot_t *slots, size_t count,
                              size_t budget_bytes)
{
    if (!cache || !slots || !count || count > SIZE_MAX / sizeof(*slots))
        return MESH_ERR_ARG;
    memset(slots, 0, count * sizeof(*slots));
    *cache = (mesh_cache_t){.slots = slots, .count = count, .budget_bytes = budget_bytes};
    return MESH_OK;
}

mesh_status_t mesh_cache_admit(mesh_cache_t *cache, size_t slot, mesh_t mesh, size_t bytes)
{
    if (!cache || !cache->slots || slot >= cache->count || cache->slots[slot].bytes || !bytes ||
        !mesh_is_live(mesh) || mesh.index_count <= 0 ||
        !isfinite(mesh.radius_m) || mesh.radius_m < 0)
        return MESH_ERR_ARG;
    if (cache->used_bytes > cache->budget_bytes ||
        bytes > cache->budget_bytes - cache->used_bytes)
        return MESH_ERR_LIMIT;
    cache->slots[slot] = (mesh_slot_t){.mesh = mesh, .bytes = bytes};
    cache->used_bytes += bytes;
    return MESH_OK;
}

mesh_t mesh_cache_get(const mesh_cache_t *cache, size_t slot)
{
    if (!cache || !cache->slots || slot >= cache->count)
        return mesh_empty();
    return cache->slots[slot].mesh;
}

mesh_t mesh_cache_evict(mesh_cache_t *cache, size_t slot)
{
    mesh_t mesh = mesh_cache_get(cache, slot);
    if (mesh_is_live(mesh)) {
        cache->used_bytes -= cache->slots[slot].bytes;
        cache->slots[slot] = (mesh_slot_t){0};
    }
    return mesh;
}
