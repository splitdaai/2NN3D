#ifndef NN_LIGHT_TILES_H
#define NN_LIGHT_TILES_H

#include "nn3d/light.h"

/* Stringified into the fragment program. Depth bands double every metre exponent. */
#define LIGHT_TILES_X 12
#define LIGHT_TILES_Y 8
#define LIGHT_TILES_Z 16
#define LIGHT_TILES_ZERO 2
#define LIGHT_TILES_TEXELS 4

enum {
    LIGHT_TILES_COUNT = LIGHT_TILES_X * LIGHT_TILES_Y * LIGHT_TILES_Z,
    LIGHT_TILES_FLOATS = LIGHT_TILES_TEXELS * 4,
    LIGHT_TILES_HEIGHT = LIGHT_TILES_COUNT + LIGHT_CLUSTER_MAX
};

/* One row per cluster, followed by one row per light. Cluster rows begin with
 * a count, followed by zero-based indices. A negative count selects the full list. */
typedef struct {
    float rows[LIGHT_TILES_HEIGHT][LIGHT_TILES_FLOATS];
} light_tiles_t;

/* Fill the cluster rows of required scratch storage from a validated, bounded list.
 * clip is the world-to-clip matrix of the receiving view, including any jitter. */
void light_tiles_build(light_tiles_t *tiles, light_list_t list, mat4_t clip);

#endif
