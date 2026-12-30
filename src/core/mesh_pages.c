/* mesh_pages.c: decode independent OBJ pages and merge shared detail requests. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "../mesh_stream_internal.h"
#include "scene_internal.h"

/* Merge a visible request into the borrowed page, retrying a failed prediction. */
static void mesh_page_demand(mesh_page_t *page, float radius_m);

/* Return the slot predicted for a borrowed node or SIZE_MAX if outside this cache. */
static size_t mesh_page_hint(const scene_node_t *node, const mesh_cache_t *cache,
                             const draw_view_t *view);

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
            mesh_page_demand(page, detail->radius_m);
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

void mesh_page_predict(mesh_page_t *pages, const mesh_cache_t *cache, const scene_t *scene,
                       const draw_view_t *view)
{
    assert(pages && cache && scene && view);
    assert(scene->count <= SCENE_MAX_NODES);
    /* Leave the entire remaining budget to a missing main or reflected page. */
    for (size_t i = 0; i < cache->count; ++i) {
        if (pages[i].wanted && !pages[i].failed && !pages[i].keep)
            return;
    }
    size_t candidate = cache->count;
    float radius_m = 0;
    for (size_t i = 0; i < scene->count; ++i) {
        const scene_node_t *node = &scene->nodes[i];
        size_t slot = mesh_page_hint(node, cache, view);
        if (slot >= cache->count || slot > candidate || pages[slot].wanted || pages[slot].keep)
            continue;
        float bound = node->detail->radius_m;
        radius_m = slot == candidate ? fminf(radius_m, bound) : bound;
        candidate = slot;
    }
    if (candidate == cache->count)
        return;
    mesh_page_t *page = &pages[candidate];
    page->radius_m = radius_m;
    page->failed = page->predicted && page->failed;
    page->predicted = true;
    page->wanted = true;
    mesh_t mesh = mesh_cache_get(cache, candidate);
    page->keep = mesh_is_live(mesh) && mesh.radius_m <= radius_m;
}

static void mesh_page_demand(mesh_page_t *page, float radius_m)
{
    assert(page && radius_m > 0);
    if (page->predicted) {
        page->predicted = false;
        page->failed = false;
    }
    if (!page->wanted || page->radius_m > radius_m)
        page->radius_m = radius_m;
    page->wanted = true;
}

static size_t mesh_page_hint(const scene_node_t *node, const mesh_cache_t *cache,
                             const draw_view_t *view)
{
    assert(node && cache && view);
    if (!node->occupied || !node->detail)
        return SIZE_MAX;
    const scene_detail_t *detail = node->detail;
    if (detail->cache != cache)
        return SIZE_MAX;
    size_t level = draw_preview_level(node, view);
    if (level == SCENE_MAX_LODS || level >= detail->count)
        return SIZE_MAX;
    return detail->levels[level].slot;
}
