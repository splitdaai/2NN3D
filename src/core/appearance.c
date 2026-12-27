/* appearance.c: renderer-independent controls for a single view. */

#include <stddef.h>

#include "nn3d/appearance.h"
#include "scene_material.h"

static const float APPEARANCE_MAX_GAIN = 2;

/* Ordered comparisons reject infinities and NaNs as well as out-of-range gains. */
static bool appearance_is_gain(float value);

appearance_t appearance_default(void)
{
    return (appearance_t){
        .surface = {.albedo = 1, .roughness = 1, .dielectric_f0 = 0.04f},
        .lighting = {.sun = 1, .sky = 1, .local = 1},
        .water = {.tint = {1, 1, 1}},
        .image = {.contrast = 1, .saturation = 1}
    };
}

bool surface_response_is_valid(surface_response_t surface)
{
    return appearance_is_gain(surface.albedo) && appearance_is_gain(surface.roughness) &&
           scene_is_unit_factor(surface.dielectric_f0);
}

bool appearance_is_valid(const appearance_t *appearance)
{
    if (appearance == NULL)
        return false;
    appearance_lighting_t light = appearance->lighting;
    vec3_t tint = appearance->water.tint;
    return surface_response_is_valid(appearance->surface) &&
           scene_is_unit_factor(light.sun) && scene_is_unit_factor(light.sky) &&
           scene_is_unit_factor(light.local) &&
           scene_is_unit_factor(tint.x) && scene_is_unit_factor(tint.y) &&
           scene_is_unit_factor(tint.z) && scene_is_unit_factor(appearance->water.ripple) &&
           appearance_is_gain(appearance->image.contrast) &&
           appearance_is_gain(appearance->image.saturation);
}

static bool appearance_is_gain(float value)
{
    return value >= 0 && value <= APPEARANCE_MAX_GAIN;
}
