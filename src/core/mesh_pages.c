/* mesh_pages.c: decode independent OBJ pages and merge shared detail requests. */

#include <math.h>
#include <stdlib.h>

#include "../mesh_stream_internal.h"
#include "scene_internal.h"

mesh_status_t mesh_page_read(mesh_cpu_t *cpu, const mesh_file_t *file)
{
    if (!cpu || !file || !*file->path)
        return MESH_ERR_ARG;
    if (!*file->key)
        return mesh_cpu_parse_obj(cpu, file->path);

    *cpu = (mesh_cpu_t){0};
    asset_pack_t *pack = NULL;
    if (asset_pack_create(&pack, file->path) != ASSET_PACK_OK)
        return MESH_ERR_FILE;
    size_t size = 0;
    mesh_status_t status = MESH_ERR_FILE;
    if (asset_pack_size(pack, &size, file->key) == ASSET_PACK_OK) {
        uint8_t *data = malloc(size);
        if (!data)
            status = MESH_ERR_ALLOC;
        else if (asset_pack_read(pack, data, size, file->key) == ASSET_PACK_OK)
            status = mesh_cpu_parse_obj_buffer(cpu, data, size);
        free(data);
    }
    asset_pack_destroy(pack);
    return status;
}

mesh_status_t mesh_page_request(mesh_page_t *pages, const scene_detail_t *detail, size_t level)
{
    if (!pages || !scene_has_valid_lod_range(detail) || !detail->cache ||
        !isfinite(detail->radius_m) || detail->radius_m <= 0)
        return MESH_ERR_ARG;
    if (level >= detail->count)
        return MESH_OK;
    for (size_t i = level; i < detail->count; ++i) {
        if (detail->levels[i].slot >= detail->cache->count)
            return MESH_ERR_ARG;
    }
    bool missing = true;
    for (size_t i = level; i < detail->count; ++i) {
        size_t slot = detail->levels[i].slot;
        mesh_page_t *page = &pages[slot];
        if (missing) {
            if (!page->wanted || page->radius_m > detail->radius_m)
                page->radius_m = detail->radius_m;
            page->wanted = true;
            /* Failed levels remain suppressed while visible. Try the next page. */
            missing = page->failed;
        }
        mesh_t mesh = mesh_cache_get(detail->cache, slot);
        if (mesh_is_live(mesh) && mesh.radius_m <= detail->radius_m) {
            page->keep = true;
            break;
        }
    }
    return MESH_OK;
}
