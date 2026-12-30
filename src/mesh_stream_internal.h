#ifndef NN_MESH_STREAM_INTERNAL_H
#define NN_MESH_STREAM_INTERNAL_H

#include "nn3d/asset_pack.h"
#include "nn3d/draw_queue.h"
#include "nn3d/path.h"
#include "nn3d/scene.h"

typedef struct {
    char path[PATH_BYTES];
    char key[ASSET_PACK_KEY_BYTES];
} mesh_file_t;

typedef struct {
    mesh_file_t file;
    float radius_m;
    size_t needed_bytes;
    bool wanted;
    bool keep;
    bool failed;
    bool predicted; /* A failed hint gets a fresh attempt on real demand. */
} mesh_page_t;

/* Decode one immutable file with private parser and pack storage. */
mesh_status_t mesh_page_read(mesh_cpu_t *cpu, const mesh_file_t *file);

/* Merge a requested level into the page table parallel to detail->cache->slots.
 * Retain a currently drawable coarser page until replacement is ready. */
mesh_status_t mesh_page_request(mesh_page_t *pages, const scene_detail_t *detail, size_t level);

/* After merging current requests, mark at most one extra slot in the borrowed table.
 * Requires a matching cache, valid scene and projected main view. */
void mesh_page_predict(mesh_page_t *pages, const mesh_cache_t *cache, const scene_t *scene,
                       const draw_view_t *view);

typedef struct mesh_worker mesh_worker_t;

/* The worker owns only its mailbox and decoder. One job at a time. */
mesh_worker_t *mesh_worker_create(void);

/* Borrow an immutable file descriptor until take or destroy. */
void mesh_worker_submit(mesh_worker_t *worker, const mesh_file_t *file);

/* Request cancellation. Still consume one completion before submitting again. */
void mesh_worker_cancel(mesh_worker_t *worker);

/* Nonblocking. If ready, transfer ownership to the context thread. */
bool mesh_worker_take(mesh_worker_t *worker, mesh_cpu_t *out, mesh_status_t *status);

/* Reclaim unread results before freeing any descriptor. Safe on NULL. */
void mesh_worker_destroy(mesh_worker_t *worker);

#endif /* NN_MESH_STREAM_INTERNAL_H */
