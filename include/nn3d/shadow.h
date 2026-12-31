#ifndef NN_SHADOW_H
#define NN_SHADOW_H

#include <stdbool.h>
#include <stdint.h>

#include "nn3d/mat.h"

enum {
    SHADOW_MIN_CASCADES = 2,
    SHADOW_MAX_CASCADES = 4,
    SHADOW_DEFAULT_SIZE = 1024
};

typedef enum {
    SHADOW_OK = 0,
    SHADOW_ERR_ARG = -1
} shadow_status_t;

/* Fixed mode uses a cube aligned with the light at center with half-width radius_m.
 * Fitted shadows ignore center and radius_m. Bias is in normalized depth units. Strength in [0,1]
 * attenuates only direct illumination. Zero bypasses the pass and allocates nothing. */
typedef struct {
    vec3_t center;
    float radius_m;
    float bias;
    float strength;
    bool filtered; /* Blend four depth comparisons. False keeps the nearest-texel edge. */
    /* Zero cascades keeps the original fixed cube. Otherwise follow a rigid camera,
     * covering near_m through distance_m with 2 to 4 square tiles. split_blend mixes
     * uniform (0) and logarithmic (1) intervals. size_px is per tile, zero uses 1024.
     * The atlas needs two tile widths on each axis. Nonzero sizes must be at
     * least four pixels. Bias scales with texel size. */
    uint32_t cascades;
    uint32_t size_px;
    float distance_m;
    float split_blend;
    bool debug_cascades;
    /* Zero redraws every frame. A nonzero revision permits reuse of unchanged depth
     * tiles. Change it after edits to borrowed mesh buffers or cutout texture data,
     * sampling state or reuse of GL names. Poses and selected meshes are tracked. */
    uint64_t cache_revision;
    /* With a nonzero revision, restrict depth updates to the projected area of
     * changed casters inside each stable tile. The default redraws whole tiles. */
    bool cache_regions;
} shadow_cfg_t;

typedef struct {
    mat4_t clip;
    vec3_t center; /* World-space centre including the light-facing caster extension. */
    float near_m;
    float far_m;
    float radius_m;
    float texel_m;
} shadow_slice_t;

typedef struct {
    shadow_slice_t slices[SHADOW_MAX_CASCADES];
} shadow_fit_t;

typedef struct {
    mat_perspective_t lens;
    mat4_t world;
} shadow_camera_t;

/* Resolve the width of one shadow map in pixels. Zero selects the default. */
uint32_t shadow_tile_size(shadow_cfg_t cfg);

/* Snap each view slice to its own light grid. The near half of the depth range
 * is reserved for up-light casters. The renderer clamps more distant casters
 * at the near plane. camera.world must be rigid. Distance must lie above near_m
 * and at or below far_m. Invalid inputs or unrepresentable slices return
 * SHADOW_ERR_ARG without changing out. Only the first cfg.cascades entries are live. */
shadow_status_t shadow_fit(shadow_fit_t *out, shadow_cfg_t cfg, vec3_t light_dir,
                           shadow_camera_t camera);

/* True for a valid cube or cascade configuration with a usable directional light. */
bool shadow_is_valid(shadow_cfg_t cfg, vec3_t light_dir);

/* Map the fixed, zero-cascade cube to clip space. Invalid inputs return
 * SHADOW_ERR_ARG without changing out. */
shadow_status_t shadow_projection(mat4_t *out, shadow_cfg_t cfg, vec3_t light_dir);

#endif /* NN_SHADOW_H */
