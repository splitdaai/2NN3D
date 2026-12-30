#ifndef NN_SKYBOX_H
#define NN_SKYBOX_H

#include "nn3d/mesh.h"
#include "nn3d/texture.h"

typedef enum {
    SKYBOX_OK = 0,
    SKYBOX_ERR_ARG = -1,
    SKYBOX_ERR_MESH = -2,
    SKYBOX_ERR_TEXTURE = -3,
    SKYBOX_ERR_ALLOC = -4,
    SKYBOX_ERR_SHADER = -5
} skybox_status_t;

enum { SKYBOX_DIFFUSE_LEVEL = 4 };

/* Owns the cube and source texture. Optional lighting maps are created together.
 * The last GGX radiance level stores diffuse irradiance divided by pi. */
typedef struct {
    mesh_t mesh;
    texture_t texture;
    texture_t radiance;
    texture_t response;
} skybox_t;

/* Empty handles. Does not touch the device. */
skybox_t skybox_empty(void);

/* Uploads the sky cube from six face files.
 * paths holds TEXTURE_CUBE_FACES files in +X, -X, +Y, -Y, +Z, -Z order.
 * Fails with SKYBOX_ERR_ARG on a NULL argument, SKYBOX_ERR_ALLOC on malloc
 * failure, SKYBOX_ERR_MESH when the cube upload fails, SKYBOX_ERR_TEXTURE
 * when a face fails. A failure leaves *out empty. */
skybox_status_t skybox_load(skybox_t *out, const char *const *paths);

/* Bake an immutable loaded sky on the current device, once per skybox.
 * Use the prepared sky as reflection_probe to enable image-based GGX lighting.
 * A NULL or empty sky returns SKYBOX_ERR_ARG. Shader and device failures return
 * SKYBOX_ERR_SHADER or SKYBOX_ERR_TEXTURE and leave the source usable. */
skybox_status_t skybox_prepare_lighting(skybox_t *sky);

/* Draws the cube. The sky program is already current. Depth and culling are the caller's. */
void skybox_draw(const skybox_t *sky);

/* Deletes the cube, source and lighting maps. Safe on an empty skybox. */
void skybox_deinit(skybox_t *sky);

#endif /* NN_SKYBOX_H */
