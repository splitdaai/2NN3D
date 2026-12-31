#ifndef NN_DAYLIGHT_H
#define NN_DAYLIGHT_H

#include <stddef.h>

#include "nn3d/vec.h"

typedef enum {
    DAYLIGHT_OK = 0,
    DAYLIGHT_ERR_ARG = -1
} daylight_status_t;

/* Linear RGB and relative intensity before exposure. Density falls by a factor of e
 * for every reciprocal falloff metres of height above world Y = 0. */
typedef struct {
    vec3_t zenith;
    vec3_t horizon;
    vec3_t ground;
    vec3_t sun;
    float intensity;
    float falloff_per_m;
} daylight_colors_t;

typedef struct {
    float hour;
    daylight_colors_t colors;
} daylight_key_t;

/* Borrow the keys while sampling. The game owns its clock and sky palette. */
typedef struct {
    const daylight_key_t *keys;
    size_t count;
    float sunrise_hour;
    float tilt_rad;
} daylight_cfg_t;

/* View depth and world heights at the two endpoints of a fog segment. */
typedef struct {
    float depth_m;
    float start_y_m;
    float end_y_m;
} daylight_ray_t;

/* Clear-air model for a locally level view. direction is a unit vector towards
 * the sun. altitude_m is the absolute eye elevation above sea level in [0,80000].
 * aerosol_depth is the vertical Mie optical depth at sea level in [0,1].
 * intensity is the unattenuated intensity in the renderer's linear units. */
typedef struct {
    vec3_t direction;
    float altitude_m;
    float aerosol_depth;
    float intensity;
} daylight_atmosphere_t;

/* Vertical optical depths above the observer. All zero selects the authored sky. */
typedef struct {
    vec3_t rayleigh;
    float mie;
} daylight_optics_t;

/* A presentation sample. The unit vector points from the viewer towards the sun. */
typedef struct {
    daylight_colors_t colors;
    vec3_t direction;
    daylight_optics_t optics;
} daylight_t;

/* Unit direction towards the sun, rising at +X and setting at -X twelve hours later.
 * Positive tilt leans the arc toward -Z at solar noon. Hours repeat every 24 hours.
 * The vector API returns zero on nonfinite input or |tilt| >= pi/2. */
vec3_t daylight_sun(float hour, float sunrise_hour, float tilt_rad);

/* Interpolate a sorted table of finite, nonnegative samples across midnight. Key hours
 * must be unique in [0, 24). The caller owns the clock and table. A single key is constant.
 * Returns DAYLIGHT_ERR_ARG on invalid input and leaves the destination untouched. */
daylight_status_t daylight_sample(const daylight_cfg_t *cfg, daylight_t *out, float hour);

/* Prepare single scattering for the sky, surfaces and direct sun. Invalid parameters,
 * negative intensity or a NULL destination return DAYLIGHT_ERR_ARG without writing. */
daylight_status_t daylight_atmosphere(daylight_t *out, daylight_atmosphere_t air);

/* Checks a manually supplied sample for a unit sun direction and valid colour parameters. */
bool daylight_is_valid(const daylight_t *day);

/* Shared sun and shadow factor for a borrowed sample. Ramps linearly from zero at
 * direction.y = 0 to one at 0.1. Returns zero for a missing sample or disabled sun. */
float daylight_visibility(const daylight_t *day);

/* Fog opacity along a segment with the given view depth and endpoint heights. With no
 * falloff this equals 1 - exp(-density * depth). Invalid arguments return zero. */
float daylight_fog(float density_per_m, float falloff_per_m, daylight_ray_t ray);

#endif /* NN_DAYLIGHT_H */
