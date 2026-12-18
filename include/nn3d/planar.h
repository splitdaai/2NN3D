#ifndef NN_PLANAR_H
#define NN_PLANAR_H

#include "nn3d/id.h"
#include "nn3d/mat.h"

/* All presets use the full drawable resolution. Only the refresh policy differs. */
typedef enum {
    PLANAR_QUALITY = 0, /* Reproject up to 0.35 px of rotation. */
    PLANAR_PERFORMANCE, /* Up to 0.75 px. */
    PLANAR_ULTRA /* Capture on every draw. */
} planar_preset_t;

/* One flat drawable. Give a world point on its plane and a unit normal toward the
 * viewer. Strength mixes reflected radiance into this node alone, from 0 to 1.
 * Advance revision after in-place changes to borrowed GPU resources, instance data
 * or other external content. The renderer compares revisions for inequality. */
typedef struct {
    nn_ref_t node;
    vec3_t point;
    vec3_t normal;
    float strength;
    planar_preset_t preset;
    uint64_t revision;
} planar_surface_t;

/* Capture inputs by value. Camera is the ordinary rigid camera world transform.
 * The renderer keeps the last successful capture unchanged across all reuses. */
typedef struct {
    planar_surface_t surface;
    mat4_t camera;
    mat4_t projection;
    int32_t width_px;
    int32_t height_px;
    bool floating;
    uint64_t content;
    uint64_t indirect_revision;
} planar_view_t;

/* Check the geometric and mix parameters. Resolve node against the current scene separately. */
bool planar_is_valid(const planar_surface_t *surface);

/* Reflect world points about a valid surface. Directions omit the translation. */
mat4_t planar_reflection(const planar_surface_t *surface);

/* True for a missing capture, a changed image input or excess rotation since capture.
 * Use a zeroed or NULL capture for a cold start. A missing current view also returns true. */
bool planar_needs_capture(const planar_view_t *captured, const planar_view_t *current);

#endif /* NN_PLANAR_H */
