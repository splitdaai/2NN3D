#ifndef NN_GRASS_H
#define NN_GRASS_H

#include "nn3d/render.h"

enum { GRASS_MAX_CARDS = 16 };

/* Recommended alpha threshold for the built-in blade mask. */
extern const float GRASS_CUTOFF;

/* A one-metre tuft made of three crossed quads and an original cutout mask.
 * Use these handles in a render_batch_t with grass=true, SCENE_CUTOUT and GRASS_CUTOFF.
 * Instances use positive uniform scale to set height in metres. */
typedef struct {
    mesh_t mesh;
    texture_t texture;
} grass_t;

/* Uploads a reusable tuft in the current GL context. Start with unused storage.
 * Returns RENDER_ERR_GL on upload failure and RENDER_ERR_ARG on a NULL pointer. */
render_status_t grass_init(grass_t *grass);

/* Upload one-metre vertical cards facing evenly around a full turn. Supply unused storage.
 * On success, out_bytes holds the vertex and index buffer size for mesh_cache_admit.
 * Reuse the tuft's mask and release the mesh with mesh_deinit. A NULL output or count outside
 * 1..GRASS_MAX_CARDS returns RENDER_ERR_ARG. An upload failure returns RENDER_ERR_GL. */
render_status_t grass_upload_cards(mesh_t *out, size_t *out_bytes, size_t count);

/* Releases both handles in the owning context. Safe on NULL or empty storage. */
void grass_deinit(grass_t *grass);

#endif /* NN_GRASS_H */
