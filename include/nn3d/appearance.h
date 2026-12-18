#ifndef NN_APPEARANCE_H
#define NN_APPEARANCE_H

#include <stdbool.h>

#include "nn3d/vec.h"

/* Albedo gain and perceptual roughness scale range from 0 to 2. Dielectric F0 is
 * the fraction reflected at normal incidence, from 0 to 1. Only GGX uses the last two. */
typedef struct {
    float albedo;
    float roughness;
    float dielectric_f0;
} surface_response_t;

/* Relative receiver weights in [0, 1]. Sky controls ambient and probe contributions.
 * These weights leave the background, fog, shadow map and emission alone. */
typedef struct {
    float sun;
    float sky;
    float local;
    bool light_props; /* Use the mesh shader for non-grass instance batches. */
} appearance_lighting_t;

/* Linear transmission tint and wave slope, all in [0, 1]. The slope perturbs the shading
 * normal of a horizontal surface in world space. Phase comes from render_pass_t.time_s. */
typedef struct {
    vec3_t tint;
    float ripple;
} appearance_water_t;

/* Linear image after tone mapping, before sRGB encoding. Both range from 0 to 2.
 * Contrast pivots on 18% grey. Saturation zero produces Rec. 709 greyscale. */
typedef struct {
    float contrast;
    float saturation;
} appearance_image_t;

typedef struct {
    surface_response_t surface;
    appearance_lighting_t lighting;
    appearance_water_t water;
    appearance_image_t image;
} appearance_t;

/* Neutral gains, 4% dielectric reflectance, no ripples, original instance path. */
appearance_t appearance_default(void);

/* Validate all controls. A missing pointer returns false. */
bool appearance_is_valid(const appearance_t *appearance);

/* Validate a scene default or one object's replacement surface. */
bool surface_response_is_valid(surface_response_t surface);

#endif /* NN_APPEARANCE_H */
