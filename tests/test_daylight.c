/* test_daylight.c: clock wrapping, interpolation and integrated height fog. */

#include <float.h>
#include <math.h>
#include <stdint.h>

#include "nn3d/daylight.h"
#include "test.h"

static const float DAYLIGHT_TEST_EPS = 1e-5f;
static const float DAYLIGHT_TEST_HALF_PI = 1.5707963268f;

/* Check the unit solar path at the horizon crossings under nonzero tilt. */
static void test_daylight_sun(void);

/* Check continuity through the final key-to-first-key interval. */
static void test_daylight_clock(void);

/* Check a negative hour against known colours between two afternoon keys. */
static void test_daylight_afternoon(void);

/* Check the contract for game-supplied samples, including the fade width. */
static void test_daylight_visibility(void);

/* A single key supplies the same light throughout the entire day. */
static void test_daylight_single(void);

/* Resolve adjacent representable hours at sunrise and across midnight. */
static void test_daylight_edges(void);

/* Check invalid table and destination handling without changing the previous result. */
static void test_daylight_config(void);

/* Reject malformed keys even outside the selected interval. */
static void test_daylight_keys(void);

/* Check the exact fog integral at known optical depths. */
static void test_daylight_fog(void);

/* Compare overhead transmission, grazing sunlight and a thinner high atmosphere. */
static void test_daylight_air(void);

/* Reject nonphysical atmosphere parameters without losing the previous sample. */
static void test_daylight_air_errors(void);

void test_daylight_run(void)
{
    test_daylight_sun();
    test_daylight_clock();
    test_daylight_afternoon();
    test_daylight_visibility();
    test_daylight_single();
    test_daylight_edges();
    test_daylight_config();
    test_daylight_keys();
    test_daylight_fog();
    test_daylight_air();
    test_daylight_air_errors();
}

static void test_daylight_air(void)
{
    daylight_atmosphere_t air = {.direction = {0, 1, 0}, .intensity = 2};
    daylight_t noon = {0};
    test_check(daylight_atmosphere(&noon, air) == DAYLIGHT_OK, "molecular sky");
    vec3_t incident = vec_make(expf(-0.0464f), expf(-0.108f), expf(-0.2648f));
    test_check(vec_near(noon.colors.sun, incident, DAYLIGHT_TEST_EPS), "vertical transmission");
    daylight_t sunset = {0};
    air.direction = vec_make(1, 0, 0);
    test_check(daylight_atmosphere(&sunset, air) == DAYLIGHT_OK, "tangent sky");
    vec3_t red = sunset.colors.sun;
    test_check(red.x > 0.19f && red.x < 0.20f && red.z < 0.001f, "finite red horizon");
    test_check(daylight_visibility(&sunset) == 0, "sunset visibility fade");
    test_check(vec_near(sunset.colors.zenith, (vec3_t){0}, 0), "zero skylight at sunset");
    test_check(vec_near(sunset.colors.ground, (vec3_t){0}, 0), "zero ground light at sunset");
    air.aerosol_depth = 0.01f;
    test_check(daylight_atmosphere(&sunset, air) == DAYLIGHT_OK, "aerosol at the horizon");
    test_check(fabsf(sunset.colors.sun.x - 0.0777f) < 0.001f, "tangent aerosol transmission");
    air.direction = noon.direction;
    air.aerosol_depth = 0.25f;
    daylight_t dust = {0};
    test_check(daylight_atmosphere(&dust, air) == DAYLIGHT_OK, "aerosol sky");
    test_check(vec_near(dust.colors.sun, vec_scale(incident, expf(-0.25f)), DAYLIGHT_TEST_EPS),
               "aerosol adds achromatic optical depth");
    air.altitude_m = 8000;
    daylight_t high = {0};
    test_check(daylight_atmosphere(&high, air) == DAYLIGHT_OK, "high sky");
    test_check(high.optics.mie < 0.001f && high.colors.sun.z > noon.colors.sun.z &&
               high.colors.zenith.z < noon.colors.zenith.z, "thinner air at altitude");
}

static void test_daylight_air_errors(void)
{
    daylight_t day = {.direction = {0, 1, 0}};
    daylight_atmosphere_t air = {.direction = {1, 0, 0}, .intensity = 1};
    air.altitude_m = NAN;
    test_check(daylight_atmosphere(&day, air) == DAYLIGHT_ERR_ARG, "NaN observer");
    air.altitude_m = -1;
    test_check(daylight_atmosphere(&day, air) == DAYLIGHT_ERR_ARG, "negative altitude");
    air.altitude_m = 80001;
    test_check(daylight_atmosphere(&day, air) == DAYLIGHT_ERR_ARG, "observer above atmosphere");
    air.altitude_m = 0;
    air.aerosol_depth = 1.01f;
    test_check(daylight_atmosphere(&day, air) == DAYLIGHT_ERR_ARG, "excess aerosol");
    air.aerosol_depth = 0;
    air.intensity = INFINITY;
    test_check(daylight_atmosphere(&day, air) == DAYLIGHT_ERR_ARG, "infinite sun");
    air.intensity = 1;
    air.direction.x = 2;
    test_check(daylight_atmosphere(&day, air) == DAYLIGHT_ERR_ARG, "non-unit sun");
    test_check(day.direction.y == 1 && day.optics.rayleigh.x == 0, "unchanged daylight");
    day.optics.mie = NAN;
    test_check(!daylight_is_valid(&day), "invalid atmosphere in borrowed sample");
}

static void test_daylight_sun(void)
{
    vec3_t noon = daylight_sun(12, 5, 0.4f);
    test_check(noon.y > 0 && noon.z < 0 && daylight_sun(0, 5, 0.4f).y < 0, "solar elevations");
    test_check(fabsf(vec_length(noon) - 1) < DAYLIGHT_TEST_EPS, "tilted sun has unit length");
    vec3_t sunrise = daylight_sun(5, 5, 0.4f);
    vec3_t sunset = daylight_sun(17, 5, 0.4f);
    test_check(sunrise.x == 1 && sunrise.y == 0 && sunrise.z == 0, "sunrise at +X");
    test_check(sunset.x == -1 && sunset.y == 0 && sunset.z == 0, "sunset at -X");
    test_check(vec_near(daylight_sun(-12, 5, 0.4f), noon, DAYLIGHT_TEST_EPS), "wrapped sun");
    test_check(daylight_sun(12, -12, 0).y == 0, "exact sunrise after a full revolution");
    test_check(vec_length(daylight_sun(12, 6, DAYLIGHT_TEST_HALF_PI)) == 0, "vertical tilt");
    test_check(vec_length(daylight_sun(12, 6, -DAYLIGHT_TEST_HALF_PI)) == 0, "negative tilt limit");
    test_check(daylight_sun(12, 6, nextafterf(DAYLIGHT_TEST_HALF_PI, 0)).y > 0,
               "tilt immediately below the limit");
    test_check(vec_length(daylight_sun(12, 6, -2)) == 0, "excess negative tilt");
    test_check(vec_length(daylight_sun(12, 6, 2)) == 0, "excess positive tilt");
}

static void test_daylight_clock(void)
{
    daylight_key_t keys[] = {
        {.hour = 2, .colors = {.intensity = 1, .zenith = {0, 1, 1}}},
        {.hour = 22, .colors = {.intensity = 3, .zenith = {1, 0, 1}}}
    };
    daylight_t before = {0};
    daylight_t after = {0};
    daylight_t midnight = {0};
    daylight_cfg_t cfg = {.keys = keys, .count = 2, .sunrise_hour = 6};
    daylight_status_t first = daylight_sample(&cfg, &before, 23.999f);
    daylight_status_t second = daylight_sample(&cfg, &after, 0.001f);
    daylight_status_t last = daylight_sample(&cfg, &midnight, 24);
    bool sampled = first == DAYLIGHT_OK && second == DAYLIGHT_OK && last == DAYLIGHT_OK;
    test_check(sampled && daylight_is_valid(&midnight) && midnight.colors.intensity == 2 &&
               vec_near(midnight.colors.zenith, vec_make(0.5f, 0.5f, 1), DAYLIGHT_TEST_EPS) &&
               vec_near(before.colors.zenith, after.colors.zenith, 0.001f), "seamless midnight");
    test_check(daylight_visibility(&midnight) == 0, "no sun at midnight");
}

static void test_daylight_afternoon(void)
{
    const daylight_key_t keys[] = {
        {.hour = 6, .colors = {.intensity = 1}},
        {.hour = 12, .colors = {.intensity = 2, .sun = {1, 2, 3}, .horizon = {6, 3, 0},
                                .falloff_per_m = 0.3f}},
        {.hour = 18, .colors = {.intensity = 3, .sun = {4, 5, 6}, .horizon = {0, 0, 3},
                                .falloff_per_m = 0.6f}}
    };
    daylight_cfg_t cfg = {.keys = keys, .count = 3, .sunrise_hour = 6};
    daylight_t day = {0};
    daylight_status_t status = daylight_sample(&cfg, &day, -8);
    test_check(status == DAYLIGHT_OK && fabsf(day.colors.intensity - 8.0f / 3) < DAYLIGHT_TEST_EPS,
               "negative hour selects the interval containing 16 h");
    test_check(vec_near(day.colors.sun, vec_make(3, 4, 5), DAYLIGHT_TEST_EPS), "sun blend");
    test_check(vec_near(day.colors.horizon, vec_make(2, 1, 2), DAYLIGHT_TEST_EPS), "horizon blend");
    test_check(fabsf(day.colors.falloff_per_m - 0.5f) < DAYLIGHT_TEST_EPS, "fog falloff blend");
}

static void test_daylight_visibility(void)
{
    daylight_t day = {.direction = {0, 2, 0}, .colors = {.intensity = 1}};
    test_check(!daylight_is_valid(&day), "reject non-unit direction");
    day.direction = vec_make(sqrtf(1 - 0.05f * 0.05f), 0.05f, 0);
    test_check(daylight_is_valid(&day) && daylight_visibility(&day) == 0.5f,
               "half strength at elevation sine 0.05");
    day.colors.intensity = 0;
    test_check(daylight_is_valid(&day) && daylight_visibility(&day) == 0,
               "unlit with the sun above the horizon");
    day.colors.ground.x = -1;
    test_check(!daylight_is_valid(&day), "reject negative ground colour");
}

static void test_daylight_single(void)
{
    daylight_key_t keys[] = {{.hour = 2, .colors = {.intensity = 1}}, {.hour = 2}};
    daylight_cfg_t cfg = {.keys = keys, .count = 1, .sunrise_hour = 6};
    daylight_t day = {0};
    daylight_status_t noon_status = daylight_sample(&cfg, &day, 12);
    test_check(noon_status == DAYLIGHT_OK &&
               daylight_visibility(&day) == 1 && day.colors.intensity == 1, "one key");
    daylight_status_t dawn = daylight_sample(&cfg, &day, 6.1f);
    test_check(dawn == DAYLIGHT_OK &&
               daylight_visibility(&day) > 0 && daylight_visibility(&day) < 1, "sunrise fade");
    float saved = day.colors.intensity;
    cfg.count = 2;
    daylight_status_t duplicate = daylight_sample(&cfg, &day, 0);
    test_check(duplicate == DAYLIGHT_ERR_ARG &&
               day.colors.intensity == saved, "duplicate hours rejected");
    keys[0].colors.sun.y = NAN;
    cfg.count = 1;
    test_check(daylight_sample(&cfg, &day, 0) == DAYLIGHT_ERR_ARG, "bad colour");
}

static void test_daylight_edges(void)
{
    daylight_t day = {.colors = {.intensity = 1}};
    day.direction = daylight_sun(nextafterf(6, 0), 6, 0);
    test_check(day.direction.y < 0 && daylight_visibility(&day) == 0, "unlit before sunrise");
    day.direction = daylight_sun(nextafterf(6, 7), 6, 0);
    test_check(daylight_visibility(&day) > 0, "sunrise begins smoothly");
    test_check(daylight_sun(18, 6, 0).y == 0, "exact sunset");
    test_check(daylight_sun(-1e-18f, 0, 0).y < 0 && daylight_sun(0, -1e-18f, 0).y > 0,
               "midnight sunrise preserves the signed phase");
    daylight_key_t keys[] = {
        {.hour = 1e-6f, .colors = {.intensity = 1, .ground = {0, 1, 0}}},
        {.hour = nextafterf(24, 0)}
    };
    double gap = 24.0 - keys[1].hour;
    float expected = (float)(gap / (gap + keys[0].hour));
    daylight_cfg_t cfg = {.keys = keys, .count = 2, .sunrise_hour = 6};
    daylight_status_t status = daylight_sample(&cfg, &day, 0);
    test_check(status == DAYLIGHT_OK &&
               fabsf(day.colors.intensity - expected) < DAYLIGHT_TEST_EPS &&
               fabsf(day.colors.ground.y - expected) < DAYLIGHT_TEST_EPS,
               "closely spaced keys across midnight");
    float saved = day.colors.intensity;
    test_check(daylight_sample(&cfg, &day, INFINITY) == DAYLIGHT_ERR_ARG, "infinite time");
    cfg.sunrise_hour = NAN;
    test_check(daylight_sample(&cfg, &day, 0) == DAYLIGHT_ERR_ARG, "nonfinite sunrise");
    cfg.sunrise_hour = 6;
    cfg.tilt_rad = INFINITY;
    test_check(daylight_sample(&cfg, &day, 0) == DAYLIGHT_ERR_ARG, "infinite tilt");
    test_check(day.colors.intensity == saved, "nonfinite clock preserves sample");
    cfg.sunrise_hour = -FLT_MAX;
    cfg.tilt_rad = 0;
    status = daylight_sample(&cfg, &day, FLT_MAX);
    test_check(status == DAYLIGHT_OK && daylight_is_valid(&day), "large finite clock stays valid");
}

static void test_daylight_config(void)
{
    daylight_key_t key = {.hour = 0};
    daylight_cfg_t cfg = {.keys = &key, .count = 1};
    daylight_t day = {.colors = {.intensity = 7}};
    test_check(daylight_sample(NULL, &day, 12) == DAYLIGHT_ERR_ARG, "no daylight configuration");
    test_check(daylight_sample(&cfg, NULL, 12) == DAYLIGHT_ERR_ARG, "no daylight destination");
    cfg.count = 0;
    test_check(daylight_sample(&cfg, &day, 12) == DAYLIGHT_ERR_ARG, "empty daylight palette");
    cfg.count = SIZE_MAX;
    test_check(daylight_sample(&cfg, &day, 12) == DAYLIGHT_ERR_ARG, "oversized daylight palette");
    cfg.count = 1;
    cfg.keys = NULL;
    test_check(daylight_sample(&cfg, &day, 12) == DAYLIGHT_ERR_ARG, "missing daylight keys");
    test_check(day.colors.intensity == 7, "bad configuration preserves sample");
}

static void test_daylight_keys(void)
{
    const daylight_key_t invalid[] = {
        {.hour = 24}, {.hour = 25}, {.hour = 10}, {.hour = NAN},
        {.hour = 18, .colors = {.sun = {-1, 0, 0}}},
        {.hour = 18, .colors = {.horizon = {0, -1, 0}}},
        {.hour = 18, .colors = {.zenith = {0, 0, -1}}},
        {.hour = 18, .colors = {.ground = {0, 0, -1}}},
        {.hour = 18, .colors = {.intensity = -1}},
        {.hour = 18, .colors = {.falloff_per_m = -1}}
    };
    daylight_key_t keys[] = {{.hour = 6}, {.hour = 12}, {.hour = 18}};
    daylight_cfg_t cfg = {.keys = keys, .count = 3, .sunrise_hour = 6};
    daylight_t day = {.colors = {.intensity = 7}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        keys[2] = invalid[i];
        daylight_status_t status = daylight_sample(&cfg, &day, 8);
        test_check(status == DAYLIGHT_ERR_ARG && day.colors.intensity == 7,
                   "invalid unused key rejects the table without changing the result");
    }
    keys[0].hour = -1;
    cfg.count = 1;
    test_check(daylight_sample(&cfg, &day, 8) == DAYLIGHT_ERR_ARG, "negative key hour");
}

static void test_daylight_fog(void)
{
    const daylight_ray_t low_ray = {10, 0, 0};
    const daylight_ray_t high_ray = {10, 50, 50};
    float low = daylight_fog(0.1f, 0.02f, low_ray);
    float high = daylight_fog(0.1f, 0.02f, high_ray);
    test_check(low > high && high > 0, "ground is hazier");
    float dense = daylight_fog(0.2f, 0.02f, low_ray);
    test_check(fabsf(dense - (1 - expf(-2))) < DAYLIGHT_TEST_EPS, "optical depth two");
    float flat = daylight_fog(0.1f, 0, (daylight_ray_t){10, -10, 50});
    test_check(fabsf(flat - (1 - expf(-1))) < DAYLIGHT_TEST_EPS, "constant density limit");
    float sloped = daylight_fog(0.1f, 0.1f, (daylight_ray_t){10, 0, 10});
    float downhill = daylight_fog(0.1f, 0.1f, (daylight_ray_t){10, 10, 0});
    test_check(fabsf(sloped - (1 - expf(-flat))) < DAYLIGHT_TEST_EPS && sloped == downhill,
               "integrated exponential density");
    float level = daylight_fog(0.1f, 0.02f, (daylight_ray_t){10, 0, 1e-6f});
    test_check(fabsf(level - low) < DAYLIGHT_TEST_EPS, "nearly horizontal limit");
    test_check(daylight_fog(0, 1, (daylight_ray_t){1, -500, 0}) == 0, "fog bypass");
    float thin = 1e-37f;
    double expected = -expm1(-(double)thin * exp(85));
    float depth = daylight_fog(thin, 1, (daylight_ray_t){1, -85, -85});
    test_check(fabs(depth - expected) < DAYLIGHT_TEST_EPS, "low altitude amplifies a thin layer");
    const daylight_ray_t extreme = {FLT_MIN, -FLT_MAX, FLT_MAX};
    test_check(daylight_fog(FLT_MIN, FLT_MAX, extreme) == 1,
               "extreme finite span saturates without overflow");
    test_check(daylight_fog(1, 1, (daylight_ray_t){0, -85, 0}) == 0, "zero depth");
    test_check(daylight_fog(1, 1, (daylight_ray_t){.depth_m = -1}) == 0, "negative depth");
    test_check(daylight_fog(1, -1, low_ray) == 0, "negative falloff");
    test_check(daylight_fog(1, 1, (daylight_ray_t){1, 0, NAN}) == 0, "nonfinite endpoint");
}
