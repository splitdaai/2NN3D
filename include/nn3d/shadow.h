#ifndef NN_SHADOW_H
#define NN_SHADOW_H

#include <stdbool.h>

#include "nn3d/mat.h"

typedef enum {
    SHADOW_OK = 0,
    SHADOW_ERR_ARG = -1
} shadow_status_t;

/* A directional shadow map covers a cube aligned with the light, centred on a world-space point.
 * radius_m is its half-width. bias is in normalized depth units. Strength in [0,1]
 * attenuates only direct illumination. Zero bypasses the pass and allocates nothing. */
typedef struct {
    vec3_t center;
    float radius_m;
    float bias;
    float strength;
    bool filtered; /* Blend four depth comparisons. False keeps the nearest-texel edge. */
} shadow_cfg_t;

/* True for finite settings with positive extent and a usable directional light. */
bool shadow_is_valid(shadow_cfg_t cfg, vec3_t light_dir);

/* Maps the world-space shadow cube to clip space. Invalid inputs return SHADOW_ERR_ARG. */
shadow_status_t shadow_projection(mat4_t *out, shadow_cfg_t cfg, vec3_t light_dir);

#endif /* NN_SHADOW_H */
