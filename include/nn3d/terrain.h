#ifndef NN_TERRAIN_H
#define NN_TERRAIN_H

#include <stdbool.h>
#include <stddef.h>

#include "nn3d/mesh.h"
#include "nn3d/vec.h"

enum {
    TERRAIN_MIN_GRID = 2,
    TERRAIN_MAX_GRID = 1025
};

typedef enum {
    TERRAIN_OK = 0,
    TERRAIN_ERR_ARG = -1,
    TERRAIN_ERR_FILE = -2,
    TERRAIN_ERR_LIMIT = -3,
    TERRAIN_ERR_ALLOC = -4
} terrain_status_t;

/* A square heightfield centred on the origin. height_m is owned, holds
 * grid * grid samples indexed [iz * grid + ix], and is NULL until an init
 * succeeds. ix and iz increase with +X and +Z. Samples are cell_m apart,
 * so the field spans (grid - 1) * cell_m on each axis. outside_m is the
 * height reported past the span. */
typedef struct {
    float *height_m;
    size_t grid;
    float cell_m;
    float outside_m;
} terrain_t;

/* Allocates a grid with every sample at height_m. outside_m matches it.
 * Fails with TERRAIN_ERR_ARG on NULL or a non-positive cell_m,
 * TERRAIN_ERR_LIMIT when grid is outside [TERRAIN_MIN_GRID,
 * TERRAIN_MAX_GRID], TERRAIN_ERR_ALLOC on allocation failure.
 * A failure leaves the terrain empty. Pair with terrain_deinit. */
terrain_status_t terrain_init_flat(terrain_t *terrain, size_t grid, float cell_m,
                                   float height_m);

/* Allocates a grid from a square 8-bit image, one sample per pixel.
 * Byte 255 maps to height_scale_m. Outside the span the height is 0.
 * Fails with TERRAIN_ERR_ARG on NULL or a non-positive cell_m or scale,
 * TERRAIN_ERR_FILE when the image cannot be decoded, TERRAIN_ERR_LIMIT
 * when it is not square or its side is outside the grid limits,
 * TERRAIN_ERR_ALLOC on allocation failure. A failure leaves the terrain
 * empty. Pair with terrain_deinit. */
terrain_status_t terrain_init_image(terrain_t *terrain, const char *path, float cell_m,
                                    float height_scale_m);

/* Releases the samples. Safe on NULL or a zeroed terrain. */
void terrain_deinit(terrain_t *terrain);

/* Bilinear height in meters. Fails with TERRAIN_ERR_ARG on a NULL pointer,
 * an empty terrain or nonfinite coordinates. */
terrain_status_t terrain_height(const terrain_t *terrain, float *out_height_m, float x_m,
                                float z_m);

/* Height on the triangles emitted by terrain_build_mesh. Use for placement
 * and collision. Outside the grid and on errors, behaves like terrain_height. */
terrain_status_t terrain_surface_height(const terrain_t *terrain, float *out_height_m,
                                        float x_m, float z_m);

/* Unit normal from central differences. Points mostly +Y on flat ground.
 * Failure modes match terrain_height. */
terrain_status_t terrain_normal(const terrain_t *terrain, vec3_t *out_normal, float x_m,
                                float z_m);

/* Fills an owned CPU grid mesh with normals and 0..1 texture coordinates.
 * Triangles wind counter-clockwise seen from above. The caller releases it
 * with mesh_cpu_deinit. Fails with TERRAIN_ERR_ARG on NULL or an empty
 * terrain and TERRAIN_ERR_ALLOC on allocation failure. */
terrain_status_t terrain_build_mesh(const terrain_t *terrain, mesh_cpu_t *out_cpu);

#endif /* NN_TERRAIN_H */
