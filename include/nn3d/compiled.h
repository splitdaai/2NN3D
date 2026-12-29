#ifndef NN_COMPILED_H
#define NN_COMPILED_H

#include "nn3d/mesh.h"
#include "nn3d/texture.h"

/* Offline, lossless mesh and RGBA8 data for little-endian binary32 hosts. */
typedef enum {
    COMPILED_OK = 0,
    COMPILED_ERR_ARG,
    COMPILED_ERR_FILE,
    COMPILED_ERR_FORMAT,
    COMPILED_ERR_ALLOC
} compiled_status_t;

/* Supply empty storage. On success, release with mesh_cpu_deinit after mesh_upload.
 * The reader validates dimensions, checksum, stream sizes and triangle indices. */
compiled_status_t compiled_mesh_load(mesh_cpu_t *out, const char *path);

/* Supply empty storage. On success, rows are bottom-first as in texture_load_2d.
 * Pass the result to texture_upload_rgba with the original colour space, then release
 * with compiled_image_deinit. */
compiled_status_t compiled_image_load(texture_rgba8_t *out, const char *path);

/* Only for images from compiled_image_load. Safe on NULL and on zeroed storage. */
void compiled_image_deinit(texture_rgba8_t *image);

#endif /* NN_COMPILED_H */
