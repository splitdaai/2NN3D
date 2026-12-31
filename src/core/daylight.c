/* daylight.c: pure helpers for a game-owned clock and sky table. */

#include <assert.h>
#include <math.h>
#include <stdint.h>

#include "nn3d/daylight.h"

static const double DAYLIGHT_HOURS = 24;
static const double DAYLIGHT_HALF_DAY = DAYLIGHT_HOURS / 2;
static const double DAYLIGHT_TAU = 6.2831853071795864769;
static const double DAYLIGHT_MAX_TILT_RAD = DAYLIGHT_TAU / 4;
static const float DAYLIGHT_HORIZON_SINE = 0.1f;
static const float DAYLIGHT_DIRECTION_EPS = 1e-4f;
/* Vertical sea-level optical depths for red, green and blue wavelengths.
 * The directional sky shader uses the same two exponential scale heights. */
static const vec3_t DAYLIGHT_MOLECULES = {0.0464f, 0.108f, 0.2648f};
static const float DAYLIGHT_RAYLEIGH_M = 8000;
static const float DAYLIGHT_MIE_M = 1200;
static const float DAYLIGHT_MAX_ELEVATION_M = 80000;
static const float DAYLIGHT_RADIUS_M = 6371000;
static const float DAYLIGHT_CURVATURE_PER_M = (float)(4 / (DAYLIGHT_TAU * DAYLIGHT_RADIUS_M));
static const float DAYLIGHT_GROUND_ALBEDO = 0.16f;
static const float DAYLIGHT_DIFFUSE_SHARE = 0.5f;
/* At optical depth exp(3) opacity already rounds to one in binary32. */
static const double DAYLIGHT_LOG_OPAQUE = 3;

/* Reduce a finite time to a signed offset within one day, preserving small negative times. */
static double daylight_offset(float hour);

/* Reject invalid colours or unordered hours in the borrowed, nonempty table. */
static daylight_status_t daylight_validate_keys(const daylight_cfg_t *cfg);

/* Find the first later key in a validated table, wrapping to index zero. */
static size_t daylight_find_next_key(const daylight_cfg_t *cfg, double time);

/* Interpolate on the enclosing interval of the validated circular table. */
static daylight_colors_t daylight_sample_colors(const daylight_cfg_t *cfg, float hour);

/* Blend a pair of linear daylight palettes at a fraction in [0, 1]. */
static daylight_colors_t daylight_blend_colors(daylight_colors_t a, daylight_colors_t b, double t);

/* Checks the colour channels for nonnegative finite values. */
static bool daylight_is_color_valid(vec3_t color);

/* Checks a complete set of interpolation endpoints. */
static bool daylight_has_valid_colors(daylight_colors_t colors);

/* Keep the fractional hour in double until the final channel value. */
static float daylight_lerp(float a, float b, double t);

/* Blend linear RGB without gamma encoding. */
static vec3_t daylight_mix(vec3_t a, vec3_t b, double t);

/* Check a borrowed sample's vertical depths, including the all-zero palette mode. */
static bool daylight_is_optics_valid(daylight_optics_t optics);

/* Approximate slant path length in vertical columns, including a finite tangent. */
static float daylight_air_mass(float elevation_sine, float height_m);

/* Compute direct RGB transmission from optical depths at the observer. */
static vec3_t daylight_transmission(daylight_optics_t optics, float elevation_sine);

vec3_t daylight_sun(float hour, float sunrise_hour, float tilt_rad)
{
    if (!isfinite(hour) || !isfinite(sunrise_hour) || !(fabs(tilt_rad) < DAYLIGHT_MAX_TILT_RAD))
        return vec_zero();
    /* Normalising a tiny negative hour to 24 before subtraction can hide a sunrise. */
    double elapsed = daylight_offset(hour) - daylight_offset(sunrise_hour);
    if (fabs(elapsed) > DAYLIGHT_HALF_DAY)
        elapsed = remainder(elapsed, DAYLIGHT_HOURS);
    if (fabs(elapsed) == DAYLIGHT_HALF_DAY)
        return vec_make(-1, 0, 0);
    double angle = elapsed * (DAYLIGHT_TAU / DAYLIGHT_HOURS);
    double height = sin(angle);
    return vec_make((float)cos(angle), (float)(height * cos(tilt_rad)),
                    (float)(-height * sin(tilt_rad)));
}

daylight_status_t daylight_sample(const daylight_cfg_t *cfg, daylight_t *out, float hour)
{
    if (cfg == NULL || out == NULL || cfg->keys == NULL || cfg->count == 0 ||
        cfg->count > SIZE_MAX / sizeof(*cfg->keys))
        return DAYLIGHT_ERR_ARG;
    vec3_t sun = daylight_sun(hour, cfg->sunrise_hour, cfg->tilt_rad);
    if (vec_dot(sun, sun) == 0)
        return DAYLIGHT_ERR_ARG;
    daylight_status_t status = daylight_validate_keys(cfg);
    if (status != DAYLIGHT_OK)
        return status;
    daylight_colors_t colors = daylight_sample_colors(cfg, hour);
    *out = (daylight_t){.colors = colors, .direction = sun};
    assert(daylight_is_valid(out));
    return DAYLIGHT_OK;
}

daylight_status_t daylight_atmosphere(daylight_t *out, daylight_atmosphere_t air)
{
    daylight_t day = {.direction = air.direction, .colors = {.intensity = air.intensity}};
    if (!out || !daylight_is_valid(&day) || !isfinite(air.altitude_m) ||
        air.altitude_m < 0 || air.altitude_m > DAYLIGHT_MAX_ELEVATION_M ||
        !isfinite(air.aerosol_depth) || air.aerosol_depth < 0 || air.aerosol_depth > 1)
        return DAYLIGHT_ERR_ARG;
    float density = expf(-air.altitude_m / DAYLIGHT_RAYLEIGH_M);
    day.optics.rayleigh = vec_scale(DAYLIGHT_MOLECULES, density);
    day.optics.mie = air.aerosol_depth * expf(-air.altitude_m / DAYLIGHT_MIE_M);
    day.colors.sun = daylight_transmission(day.optics, air.direction.y);
    /* Approximate the diffuse hemispheres for lighting. The shader evaluates each
     * actual sky ray separately, including the directional phase functions. */
    float flux = air.intensity * daylight_visibility(&day);
    vec3_t white = vec_make(1, 1, 1);
    vec3_t vertical = daylight_transmission(day.optics, 1);
    vec3_t tangent = daylight_transmission(day.optics, 0);
    day.colors.zenith = vec_scale(vec_sub(white, vertical), flux * DAYLIGHT_DIFFUSE_SHARE);
    day.colors.horizon = vec_scale(vec_sub(white, tangent), flux * DAYLIGHT_DIFFUSE_SHARE);
    day.colors.ground = vec_scale(day.colors.sun, flux * DAYLIGHT_GROUND_ALBEDO);
    assert(daylight_is_valid(&day));
    assert(day.optics.rayleigh.x > 0);
    *out = day;
    return DAYLIGHT_OK;
}

bool daylight_is_valid(const daylight_t *day)
{
    return day != NULL && daylight_has_valid_colors(day->colors) &&
           daylight_is_optics_valid(day->optics) &&
           fabsf(vec_dot(day->direction, day->direction) - 1) <= DAYLIGHT_DIRECTION_EPS;
}

float daylight_visibility(const daylight_t *day)
{
    if (day == NULL || !(day->colors.intensity > 0))
        return 0;
    return vec_clampf(day->direction.y / DAYLIGHT_HORIZON_SINE, 0, 1);
}

float daylight_fog(float density_per_m, float falloff_per_m, daylight_ray_t ray)
{
    float start_y_m = ray.start_y_m;
    float end_y_m = ray.end_y_m;
    float depth_m = ray.depth_m;
    if (!isfinite(density_per_m) || density_per_m <= 0 || !isfinite(depth_m) || depth_m <= 0 ||
        !isfinite(falloff_per_m) || falloff_per_m < 0 || !isfinite(start_y_m) ||
        !isfinite(end_y_m))
        return 0;
    /* Integrate from the lower endpoint. expm1 retains accuracy near horizontal. */
    double k = falloff_per_m;
    double depth = (double)density_per_m * depth_m;
    if (k == 0)
        return (float)-expm1(-depth);
    double span = k * fabs((double)end_y_m - start_y_m);
    double weight = span == 0 ? 1 : -expm1(-span) / span;
    double lower = fmin(start_y_m, end_y_m);
    /* Limit the complete optical depth. Capping the altitude term alone
     * underestimates the opacity of very thin layers below the world origin. */
    double log_depth = log(depth * weight) - k * lower;
    return log_depth >= DAYLIGHT_LOG_OPAQUE ? 1 : (float)-expm1(-exp(log_depth));
}

static double daylight_offset(float hour)
{
    assert(isfinite(hour));
    return fabsf(hour) < DAYLIGHT_HOURS ? hour : fmod(hour, DAYLIGHT_HOURS);
}

static daylight_status_t daylight_validate_keys(const daylight_cfg_t *cfg)
{
    assert(cfg != NULL && cfg->keys != NULL && cfg->count > 0);
    const daylight_key_t *keys = cfg->keys;
    for (size_t i = 0; i < cfg->count; i++) {
        float hour = keys[i].hour;
        if (!(hour >= 0 && hour < DAYLIGHT_HOURS) || (i > 0 && hour <= keys[i - 1].hour))
            return DAYLIGHT_ERR_ARG;
        if (!daylight_has_valid_colors(keys[i].colors))
            return DAYLIGHT_ERR_ARG;
    }
    return DAYLIGHT_OK;
}

static size_t daylight_find_next_key(const daylight_cfg_t *cfg, double time)
{
    assert(cfg && cfg->keys && cfg->count > 0);
    assert(time >= 0 && time <= DAYLIGHT_HOURS);
    const daylight_key_t *keys = cfg->keys;
    for (size_t i = 0; i < cfg->count; i++) {
        if (keys[i].hour > time)
            return i;
    }
    return 0;
}

static daylight_colors_t daylight_sample_colors(const daylight_cfg_t *cfg, float hour)
{
    assert(cfg && cfg->keys && cfg->count > 0);
    double time = daylight_offset(hour);
    if (time < 0)
        time += DAYLIGHT_HOURS;
    size_t next = daylight_find_next_key(cfg, time);
    size_t previous = next == 0 ? cfg->count - 1 : next - 1;
    const daylight_key_t *keys = cfg->keys;
    double start = keys[previous].hour;
    double end = keys[next].hour;
    if (time < start)
        time += DAYLIGHT_HOURS;
    if (end <= start)
        end += DAYLIGHT_HOURS;
    assert(end > start);
    double t = (time - start) / (end - start);
    return daylight_blend_colors(keys[previous].colors, keys[next].colors, t);
}

static daylight_colors_t daylight_blend_colors(daylight_colors_t a, daylight_colors_t b, double t)
{
    assert(t >= 0 && t <= 1);
    return (daylight_colors_t){
        .zenith = daylight_mix(a.zenith, b.zenith, t),
        .horizon = daylight_mix(a.horizon, b.horizon, t),
        .ground = daylight_mix(a.ground, b.ground, t),
        .sun = daylight_mix(a.sun, b.sun, t),
        .intensity = daylight_lerp(a.intensity, b.intensity, t),
        .falloff_per_m = daylight_lerp(a.falloff_per_m, b.falloff_per_m, t)
    };
}

static bool daylight_is_color_valid(vec3_t color)
{
    return isfinite(color.x) && color.x >= 0 && isfinite(color.y) && color.y >= 0 &&
           isfinite(color.z) && color.z >= 0;
}

static bool daylight_has_valid_colors(daylight_colors_t colors)
{
    return daylight_is_color_valid(colors.zenith) && daylight_is_color_valid(colors.horizon) &&
           daylight_is_color_valid(colors.ground) && daylight_is_color_valid(colors.sun) &&
           isfinite(colors.intensity) && colors.intensity >= 0 &&
           isfinite(colors.falloff_per_m) && colors.falloff_per_m >= 0;
}

static float daylight_lerp(float a, float b, double t)
{
    return (float)(a + ((double)b - a) * t);
}

static vec3_t daylight_mix(vec3_t a, vec3_t b, double t)
{
    return vec_make(daylight_lerp(a.x, b.x, t), daylight_lerp(a.y, b.y, t),
                    daylight_lerp(a.z, b.z, t));
}

static bool daylight_is_optics_valid(daylight_optics_t optics)
{
    vec3_t depth = optics.rayleigh;
    if (depth.x == 0 && depth.y == 0 && depth.z == 0)
        return optics.mie == 0;
    return depth.x > 0 && depth.x <= 1 && depth.y > 0 && depth.y <= 1 &&
           depth.z > 0 && depth.z <= 1 && optics.mie >= 0 && optics.mie <= 1;
}

static float daylight_air_mass(float elevation_sine, float height_m)
{
    assert(isfinite(elevation_sine));
    assert(height_m > 0);
    /* Match the exponential atmosphere's tangent integral sqrt(pi R / 2H)
     * at the horizon and the plane-parallel limit towards the zenith. */
    float sine = vec_clampf(elevation_sine, 0, 1);
    float curvature = DAYLIGHT_CURVATURE_PER_M * height_m;
    return 1 / sqrtf(curvature + (1 - curvature) * sine * sine);
}

static vec3_t daylight_transmission(daylight_optics_t optics, float elevation_sine)
{
    assert(daylight_is_optics_valid(optics));
    assert(isfinite(elevation_sine));
    float molecules = daylight_air_mass(elevation_sine, DAYLIGHT_RAYLEIGH_M);
    float dust = optics.mie * daylight_air_mass(elevation_sine, DAYLIGHT_MIE_M);
    vec3_t depth = vec_scale(optics.rayleigh, molecules);
    return vec_make(expf(-depth.x - dust), expf(-depth.y - dust), expf(-depth.z - dust));
}
