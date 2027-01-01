/* mesh_worker_web.c: poll one dedicated Web Worker without shared memory or GL imports. */

#include <assert.h>
#include <emscripten/em_js.h>
#include <emscripten/em_macros.h>
#include <stdlib.h>

#include "../core/mesh_stream_internal.h"

EM_JS_DEPS(mesh_requests, "$UTF8ToString");

struct mesh_worker {
    size_t vertices;
    size_t indices;
};

/* A terminated worker's callbacks close over its own mailbox, never a new C allocation. */
EM_JS(int, mesh_web_open, (mesh_worker_t *token), {
    try {
        const file = 'nn3d_mesh_worker.js';
        const url = Module['locateFile'] ? Module['locateFile'](file, scriptDirectory)
                                         : scriptDirectory + file;
        const worker = new Worker(url);
        const box = {worker};
        worker.onmessage = e => { box.result = e.data; };
        worker.onerror = worker.onmessageerror = () => { box.failed = true; };
        if (!Module['meshWorkers']) Module['meshWorkers'] = new Map();
        Module['meshWorkers'].set(token, box);
        return 1;
    } catch (error) {
        return 0;
    }
})

EM_JS(void, mesh_web_submit, (mesh_worker_t *token, const char *path, const char *key), {
    const box = Module['meshWorkers'].get(token);
    box.result = null;
    if (!box.failed) {
        box.worker.postMessage({path: UTF8ToString(path), key: UTF8ToString(key)});
    }
})

EM_JS(void, mesh_web_cancel, (mesh_worker_t *token), {
    const box = Module['meshWorkers'].get(token);
    if (!box.failed && !box.result) box.worker.postMessage({cancel: true});
})

EM_JS(int, mesh_web_poll, (mesh_worker_t *token, size_t *vertices, size_t *indices), {
    const box = Module['meshWorkers'].get(token);
    if (box.failed) return -1;
    if (!box.result) return 0;
    if (box.result.status) return box.result.status;
    if (box.result.error) return -1;
    HEAPU32[vertices >>> 2] = box.result.vertices.length;
    HEAPU32[indices >>> 2] = box.result.indices.length;
    return 1;
})

EM_JS(void, mesh_web_take, (mesh_worker_t *token, mesh_vertex_t *vertices, uint32_t *indices), {
    const box = Module['meshWorkers'].get(token);
    HEAPU8.set(box.result.vertices, vertices);
    HEAPU8.set(box.result.indices, indices);
    box.result = null;
})

EM_JS(void, mesh_web_close, (mesh_worker_t *token), {
    const boxes = Module['meshWorkers'];
    boxes.get(token).worker.terminate();
    boxes.delete(token);
})

mesh_worker_t *mesh_worker_create(void)
{
    mesh_worker_t *worker = calloc(1, sizeof(*worker));
    if (worker && !mesh_web_open(worker)) {
        free(worker);
        return NULL;
    }
    return worker;
}

void mesh_worker_submit(mesh_worker_t *worker, const mesh_file_t *file)
{
    assert(worker && file);
    mesh_web_submit(worker, file->path, file->key);
}

void mesh_worker_cancel(mesh_worker_t *worker)
{
    assert(worker);
    mesh_web_cancel(worker);
}

bool mesh_worker_take(mesh_worker_t *worker, mesh_cpu_t *out, mesh_status_t *status)
{
    assert(worker && out && status);
    int ready = mesh_web_poll(worker, &worker->vertices, &worker->indices);
    if (!ready)
        return false;
    *status = ready < -1 ? (mesh_status_t)ready : MESH_ERR_FILE;
    if (ready < 0 || !worker->vertices || !worker->indices ||
        worker->vertices % sizeof(mesh_vertex_t) || worker->indices % sizeof(uint32_t))
        return true;
    out->vertices = malloc(worker->vertices);
    out->indices = malloc(worker->indices);
    if (!out->vertices || !out->indices) {
        mesh_cpu_deinit(out);
        *status = MESH_ERR_ALLOC;
        return true;
    }
    mesh_web_take(worker, out->vertices, out->indices);
    out->vertex_count = worker->vertices / sizeof(mesh_vertex_t);
    out->index_count = worker->indices / sizeof(uint32_t);
    *status = MESH_OK;
    return true;
}

void mesh_worker_destroy(mesh_worker_t *worker)
{
    if (worker)
        mesh_web_close(worker);
    free(worker);
}
