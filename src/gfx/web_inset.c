/* A browser instance pass composited into the current game's WebGL display. */

#include <assert.h>

#include "nn3d/web_inset.h"

enum { WEB_INSET_ATTEMPTS = 2, WEB_INSET_RETRY_GL = -1 };

/* Claim the module's browser device, or fail if one already exists. */
extern bool web_inset_open(bool request_gpu);

/* Bind a complete offscreen destination or return zero without touching the game. */
extern int32_t web_inset_begin(int32_t x, int32_t y, int32_t width, int32_t height);

/* Restore the game destination. A failed GPU pass can retry once on WebGL. */
extern int32_t web_inset_end(bool drawn);

/* Discard the device, including any pending asynchronous acquisition. */
extern void web_inset_close(void);

/* Recreate the resident batch when the host changes backend at a frame boundary. */
static bool web_inset_upload(web_inset_t *inset, int32_t backend, const instance_t *items);

web_inset_status_t web_inset_init(web_inset_t *inset, const mesh_cpu_t *mesh,
                                  size_t count, bool request_gpu)
{
    if (!inset || inset->mesh || !mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertex_count || !mesh->index_count || !count || count > WEB_MAX_INSTANCES)
        return WEB_INSET_ERR_ARG;
    if (!web_inset_open(request_gpu))
        return WEB_INSET_ERR_HOST;
    *inset = (web_inset_t){.mesh = mesh, .count = count};
    return WEB_INSET_OK;
}

web_inset_status_t web_inset_draw(web_inset_t *inset, web_inset_rect_t rect,
                                  const web_instances_view_t *view, const instance_t *items)
{
    if (!inset || !inset->mesh || !items || !view ||
        rect.x < 0 || rect.y < 0 || rect.width <= 0 || rect.height <= 0)
        return WEB_INSET_ERR_ARG;
    for (size_t i = 0; i < WEB_INSET_ATTEMPTS; ++i) {
        int32_t backend = web_inset_begin(rect.x, rect.y, rect.width, rect.height);
        if (!backend)
            return WEB_INSET_ERR_HOST;
        bool ready = web_inset_upload(inset, backend, items);
        int32_t result = web_inset_end(ready && web_instances_draw(inset->batch, view));
        if (result != WEB_INSET_RETRY_GL)
            return result ? WEB_INSET_OK : WEB_INSET_ERR_DRAW;
    }
    return WEB_INSET_ERR_DRAW;
}

void web_inset_deinit(web_inset_t *inset)
{
    if (!inset || !inset->mesh)
        return;
    web_instances_destroy(inset->batch);
    web_inset_close();
    *inset = (web_inset_t){0};
}

static bool web_inset_upload(web_inset_t *inset, int32_t backend, const instance_t *items)
{
    assert(inset && inset->mesh && items);
    assert(backend > 0 && inset->count);
    if (inset->batch && inset->backend == backend)
        return web_instances_update(inset->batch, 0, items, inset->count);
    web_instances_destroy(inset->batch);
    inset->backend = backend;
    inset->batch = web_instances_create(inset->mesh, items, inset->count);
    return inset->batch != NULL;
}
