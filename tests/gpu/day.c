/* day.c: analytic sky and fog checks in a level camera looking along -Z. */

#include <assert.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/color.h"

enum {
    DAY_HORIZON_X = 216,
    DAY_HORIZON_Y = GPU_HEIGHT / 2,
    DAY_BOX_X = GPU_WIDTH / 2,
    DAY_TOP_Y = 72,
    DAY_SIDE_Y = 61,
    DAY_NIGHT_MAX = 32,
    DAY_TOLERANCE = 2,
    DAY_DRY_DELTA = 8,
    DAY_WALL_WIDTH = GPU_WIDTH - 1,
    DAY_WALL_HEIGHT = GPU_HEIGHT - 1,
    DAY_WALL_CENTRE = DAY_WALL_HEIGHT / 2,
    DAY_WALL_BELOW = DAY_WALL_CENTRE - 8,
    DAY_WALL_ABOVE = DAY_WALL_CENTRE + 64
};

static const float DAY_FOG_PER_M = 0.025f;
/* Keep the horizontal ray 85 scale heights below zero. The upper ray tests
 * the closed form well beyond the range of its near-horizontal expansion. */
static const float DAY_WALL_FALLOFF_PER_M = 8;
static const float DAY_WALL_Y_M = -85 / DAY_WALL_FALLOFF_PER_M;
static const float DAY_WALL_FOG_PER_M = 1e-37f;
static const float DAY_EYE_HEIGHT_M = 3;
static const float DAY_SHADOW_RADIUS_M = 20;
static const float DAY_DIM_SCALE = 0.25f;
static const float DAY_BOX_Z_M = -5;
/* At camera height the lamp sits a metre above the two-metre block. */
static const light_t DAY_LAMP = {
    .position = {0, DAY_EYE_HEIGHT_M, DAY_BOX_Z_M},
    .color = {0, 1, 0}, .intensity = 1, .range_m = 3
};

static const camera_cfg_t DAY_CAMERA = {
    .lens = {.fov_y_rad = 1.570796327f, .near_m = 0.1f, .far_m = 1000},
    .chase = {.min_length_m = 1, .terrain_samples = 1}
};
static const daylight_key_t DAY_KEYS[] = {
    {.hour = 0, .colors = {.zenith = {0.002f, 0.003f, 0.006f},
                           .horizon = {0.004f, 0.006f, 0.012f},
                           .ground = {0.001f, 0.001f, 0.001f}, .sun = {1, 1, 1},
                           .intensity = 1, .falloff_per_m = 0.1f}},
    {.hour = 12, .colors = {.zenith = {0.25f, 0.4f, 0.8f}, .horizon = {0.6f, 0.7f, 0.8f},
                            .ground = {0.05f, 0.04f, 0.03f}, .sun = {1, 0.85f, 0.7f},
                            .intensity = 1.25f, .falloff_per_m = 0.1f}}
};

static const daylight_cfg_t DAY_CYCLE = {
    .keys = DAY_KEYS, .count = sizeof(DAY_KEYS) / sizeof(DAY_KEYS[0]),
    .sunrise_hour = 6, .tilt_rad = 1.1f
};

typedef struct {
    scene_material_t material;
    vec3_t position;
    vec3_t scale;
} day_block_t;

/* Each row overflows only the indicated radiance after multiplication. */
typedef struct {
    daylight_colors_t colors;
    float sky_intensity;
} day_overflow_t;

static const day_overflow_t DAY_OVERFLOWS[] = {
    {.colors = {.sun = {0, 2, 0}, .intensity = FLT_MAX}, .sky_intensity = 1},
    {.colors = {.zenith = {2, 0, 0}}, .sky_intensity = FLT_MAX},
    {.colors = {.horizon = {0, 2, 0}}, .sky_intensity = FLT_MAX},
    {.colors = {.ground = {0, 0, 2}}, .sky_intensity = FLT_MAX}
};

/* Build the receiver scene in caller storage using the fixture's white block. */
static gpu_status_t day_build_scene(const game_t *game, scene_t *scene, camera_t *camera,
                                    gpu_day_case_t which);

/* Render a daylight case with either fixed or cascaded shadows into caller storage. */
static gpu_status_t day_capture(game_t *game, gpu_frame_t *out, gpu_day_case_t which,
                                bool cascades);

/* Capture the borrowed pass at its native dimensions, propagating readback failures. */
static gpu_status_t day_capture_pass(game_t *game, gpu_frame_t *frame, const render_pass_t *pass);

/* Require the fixture renderer to reject each overflow before drawing. */
static bool day_is_overflow_rejected(game_t *game);

/* Compare noon with midnight, including the shadow pass draw count. */
static gpu_status_t day_check_cycle(game_t *game);

/* Compare cascaded midnight to the unshadowed frame in candidate and its draw statistics. */
static gpu_status_t day_check_cascades(game_t *game, uint64_t fixed_noon_draws);

/* Check white diffuse and metallic surfaces with the direct light disabled. */
static gpu_status_t day_check_ambient(game_t *game);

/* The green lamp must brighten the ambient baseline without changing the red sky term. */
static gpu_status_t day_check_lamp(game_t *game);

/* Check optical depth at three heights on a black wall one metre from the camera. */
static gpu_status_t day_check_low_fog(game_t *game, gpu_frame_t *frame);

/* Render a thin black wall at 500 m against the sunlit atmosphere. */
static gpu_status_t day_capture_air(game_t *game, gpu_frame_t *frame, float altitude_m);

/* Test the solar lobe, finite haze and altitude response in the same view. */
static gpu_status_t day_check_air(game_t *game);

/* Confirm the fogged terrain approaches the sky at the same screen column. */
static bool day_is_horizon_matched(const gpu_frame_t *noon, const gpu_frame_t *dry);

/* Compare a borrowed wall pixel to the CPU height integral for that ray. */
static bool day_is_fog_matched(const gpu_frame_t *frame, size_t row);

/* Create a level camera in a fresh scene at the supplied world height. */
static gpu_status_t day_place_camera(scene_t *scene, camera_t *camera, float height);

/* Place one textured block in the test scene. */
static gpu_status_t day_add_block(const game_t *game, scene_t *scene, day_block_t block);

/* Check the expected sky radiance on the box faces plus the horizon. */
static bool day_is_hemisphere_lit(const gpu_frame_t *frame, float scale);

/* Accept up to DAY_TOLERANCE display codes of dither or rounding. */
static bool day_is_red_matched(uint8_t actual, float linear);

/* Measure mean display luminance in the borrowed capture. */
static double day_measure_luma(const gpu_frame_t *frame);

gpu_status_t gpu_day_capture(game_t *game, gpu_frame_t *out, gpu_day_case_t which)
{
    if (game == NULL || out == NULL || (size_t)which >= GPU_DAY_OFF)
        return GPU_ERR_ARG;
    return day_capture(game, out, which, false);
}

static gpu_status_t day_capture(game_t *game, gpu_frame_t *out, gpu_day_case_t which,
                                bool cascades)
{
    assert(game && out && (size_t)which < GPU_DAY_OFF);
    bool night = which == GPU_DAY_MIDNIGHT || which == GPU_DAY_NO_SHADOW;
    daylight_t day = {0};
    float hour = night ? DAY_KEYS[0].hour : DAY_KEYS[1].hour;
    daylight_status_t sampled = daylight_sample(&DAY_CYCLE, &day, hour);
    if (sampled != DAYLIGHT_OK)
        return GPU_ERR_SCENE;
    bool dim = which == GPU_DAY_DIM || which == GPU_DAY_DIM_METAL;
    if (which == GPU_DAY_AMBIENT || which == GPU_DAY_LAMP || dim)
        day.colors.intensity = 0;
    camera_t camera = {0};
    scene_t *scene = calloc(1, sizeof(*scene));
    if (scene == NULL)
        return GPU_ERR_ALLOC;
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .daylight = &day,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.tone = RENDER_TONE_NONE, .exposure = 1, .shadow = gpu_copy_shadow(),
                .sky_intensity = dim ? DAY_DIM_SCALE : 1}
    };
    if (which == GPU_DAY_LAMP)
        pass.local_lights = (light_list_t){.lights = &DAY_LAMP, .count = 1};
    pass.env.shadow.radius_m = DAY_SHADOW_RADIUS_M;
    if (cascades) {
        pass.env.shadow.cascades = SHADOW_MIN_CASCADES;
        pass.env.shadow.distance_m = DAY_SHADOW_RADIUS_M;
    }
    if (which == GPU_DAY_NO_SHADOW)
        pass.env.shadow.strength = 0;
    gpu_status_t status = day_build_scene(game, scene, &camera, which);
    if (status == GPU_OK)
        status = day_capture_pass(game, out, &pass);
    free(scene);
    return status;
}

gpu_status_t gpu_check_day(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    if (!day_is_overflow_rejected(game))
        return GPU_ERR_RENDER;
    gpu_status_t status = day_check_cycle(game);
    if (status != GPU_OK)
        return status;
    status = day_check_ambient(game);
    if (status != GPU_OK)
        return status;
    status = day_check_low_fog(game, &game->baseline);
    if (status != GPU_OK)
        return status;
    return day_check_air(game);
}

static bool day_is_overflow_rejected(game_t *game)
{
    assert(game);
    daylight_t day = {.direction = {0, 1, 0}};
    render_pass_t pass = {
        .scene = &game->scene, .camera = &game->camera, .daylight = &day,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.tone = RENDER_TONE_NONE, .exposure = 1}
    };
    for (size_t i = 0; i < sizeof(DAY_OVERFLOWS) / sizeof(DAY_OVERFLOWS[0]); i++) {
        day.colors = DAY_OVERFLOWS[i].colors;
        pass.env.sky_intensity = DAY_OVERFLOWS[i].sky_intensity;
        render_status_t status = render_draw(&game->renderer, &pass);
        if (status != RENDER_ERR_ARG)
            return false;
    }
    return render_device_is_ok();
}

static gpu_status_t day_check_cycle(game_t *game)
{
    assert(game);
    gpu_frame_t *a = &game->baseline;
    gpu_frame_t *b = &game->candidate;
    gpu_status_t status = gpu_day_capture(game, a, GPU_DAY_NOON);
    if (status != GPU_OK)
        return status;
    uint64_t noon_draws = game->renderer.stats.draw_calls;
    status = gpu_day_capture(game, b, GPU_DAY_DRY);
    if (status != GPU_OK)
        return status;
    bool horizon = day_is_horizon_matched(a, b);
    status = gpu_day_capture(game, a, GPU_DAY_MIDNIGHT);
    if (status != GPU_OK)
        return status;
    uint64_t night_draws = game->renderer.stats.draw_calls;
    status = gpu_day_capture(game, b, GPU_DAY_NO_SHADOW);
    if (status != GPU_OK)
        return status;
    /* A black sun can hide an unnecessary depth pass. Check the work as well as the pixels. */
    bool bypass = night_draws < noon_draws && night_draws == game->renderer.stats.draw_calls;
    double mean = day_measure_luma(a);
    bool night = bypass && mean < (double)DAY_NIGHT_MAX && memcmp(a, b, sizeof(*a)) == 0;
    printf("Daylight draws at noon %" PRIu64 ", midnight %" PRIu64 "\n", noon_draws, night_draws);
    printf("%s noon horizon, %s midnight (mean %.2f)\n",
           horizon ? "PASS" : "FAIL", night ? "PASS" : "FAIL", mean);
    if (!horizon || !night)
        return GPU_ERR_PICTURE;
    return day_check_cascades(game, noon_draws);
}

static gpu_status_t day_check_cascades(game_t *game, uint64_t fixed_noon_draws)
{
    assert(game);
    perf_render_t unshadowed = game->renderer.stats;
    gpu_frame_t *frame = &game->baseline;
    gpu_status_t status = day_capture(game, frame, GPU_DAY_NOON, true);
    if (status != GPU_OK)
        return status;
    uint64_t noon_draws = game->renderer.stats.draw_calls;
    status = day_capture(game, frame, GPU_DAY_MIDNIGHT, true);
    if (status != GPU_OK)
        return status;
    perf_render_t night = game->renderer.stats;
    /* The ground spans every cascade at noon. At midnight even hidden depth work must stop. */
    bool bypass = night.draw_calls == unshadowed.draw_calls &&
                  night.triangles == unshadowed.triangles;
    bool matched = memcmp(frame, &game->candidate, sizeof(*frame)) == 0;
    bool ok = noon_draws > fixed_noon_draws && bypass && matched;
    printf("%s cascade draws at noon %" PRIu64 ", midnight %" PRIu64 "\n",
           ok ? "PASS" : "FAIL", noon_draws, night.draw_calls);
    return ok ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t day_check_ambient(game_t *game)
{
    assert(game);
    gpu_status_t status = gpu_day_capture(game, &game->baseline, GPU_DAY_AMBIENT);
    if (status != GPU_OK)
        return status;
    status = gpu_day_capture(game, &game->candidate, GPU_DAY_DIM);
    if (status != GPU_OK)
        return status;
    bool full = day_is_hemisphere_lit(&game->baseline, 1);
    bool dim = day_is_hemisphere_lit(&game->candidate, DAY_DIM_SCALE);
    printf("%s hemisphere\n", full && dim ? "PASS" : "FAIL");
    if (!full || !dim)
        return GPU_ERR_PICTURE;
    /* White metal has unit specular reflectance and no diffuse contribution. */
    status = gpu_day_capture(game, &game->candidate, GPU_DAY_DIM_METAL);
    if (status != GPU_OK)
        return status;
    bool metal = day_is_hemisphere_lit(&game->candidate, DAY_DIM_SCALE);
    printf("%s metallic hemisphere\n", metal ? "PASS" : "FAIL");
    if (!metal)
        return GPU_ERR_PICTURE;
    return day_check_lamp(game);
}

static gpu_status_t day_check_lamp(game_t *game)
{
    assert(game);
    gpu_status_t status = gpu_day_capture(game, &game->candidate, GPU_DAY_LAMP);
    if (status != GPU_OK)
        return status;
    size_t top = DAY_TOP_Y * GPU_WIDTH + DAY_BOX_X;
    int32_t gain = game->candidate.pixels[top][1] - game->baseline.pixels[top][1];
    bool lit = gain > DAY_TOLERANCE && day_is_hemisphere_lit(&game->candidate, 1);
    printf("%s local light with daylight, green gain %" PRId32 "\n", lit ? "PASS" : "FAIL", gain);
    return lit ? GPU_OK : GPU_ERR_PICTURE;
}

static bool day_is_horizon_matched(const gpu_frame_t *noon, const gpu_frame_t *dry)
{
    assert(noon && dry);
    size_t sky = DAY_HORIZON_Y * GPU_WIDTH + DAY_HORIZON_X;
    size_t land = sky - GPU_WIDTH;
    bool terrain = false;
    for (size_t i = 0; i < GPU_RGB; i++) {
        int ground = noon->pixels[land][i];
        /* The dry control proves the lower pixel belongs to geometry. */
        terrain = terrain || abs(ground - dry->pixels[land][i]) > DAY_DRY_DELTA;
        if (abs(ground - noon->pixels[sky][i]) > DAY_TOLERANCE)
            return false;
    }
    return terrain;
}

static gpu_status_t day_check_low_fog(game_t *game, gpu_frame_t *frame)
{
    assert(game && frame);
    /* Odd dimensions put the centre ray exactly on the horizontal. White
     * horizon fog over black geometry isolates opacity in the red channel. */
    daylight_t day = {.colors = {.horizon = {1, 1, 1}, .falloff_per_m = DAY_WALL_FALLOFF_PER_M},
                      .direction = {0, 1, 0}};
    scene_t *scene = calloc(1, sizeof(*scene));
    if (scene == NULL)
        return GPU_ERR_ALLOC;
    camera_t camera = {0};
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .daylight = &day,
        .width_px = DAY_WALL_WIDTH, .height_px = DAY_WALL_HEIGHT,
        .env = {.tone = RENDER_TONE_NONE, .exposure = 1, .sky_intensity = 1}
    };
    gpu_status_t status = day_place_camera(scene, &camera, DAY_WALL_Y_M);
    day_block_t wall = {.material = {.fog_per_m = DAY_WALL_FOG_PER_M},
                        .position = {0, DAY_WALL_Y_M - 1, -1.5f}, .scale = {1, 1, 1}};
    if (status == GPU_OK)
        status = day_add_block(game, scene, wall);
    if (status == GPU_OK) {
        scene_update(scene);
        status = day_capture_pass(game, frame, &pass);
    }
    free(scene);
    if (status != GPU_OK)
        return status;
    bool level = day_is_fog_matched(frame, DAY_WALL_CENTRE);
    bool down = day_is_fog_matched(frame, DAY_WALL_BELOW);
    bool up = day_is_fog_matched(frame, DAY_WALL_ABOVE);
    return level && down && up ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t day_capture_air(game_t *game, gpu_frame_t *frame, float altitude_m)
{
    assert(game && frame);
    daylight_t day = {0};
    daylight_atmosphere_t air = {
        .direction = vec_normalize(vec_make(1, 0.4f, -1)), .intensity = 1.5f,
        .aerosol_depth = 0.075f, .altitude_m = altitude_m
    };
    if (daylight_atmosphere(&day, air) != DAYLIGHT_OK)
        return GPU_ERR_RENDER;
    scene_t *scene = calloc(1, sizeof(*scene));
    if (!scene)
        return GPU_ERR_ALLOC;
    camera_t camera = {0};
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .daylight = &day,
        .width_px = DAY_WALL_WIDTH, .height_px = DAY_WALL_HEIGHT,
        .env = {.tone = RENDER_TONE_NONE, .exposure = 1, .sky_intensity = 1}
    };
    gpu_status_t status = day_place_camera(scene, &camera, 0);
    day_block_t wall = {.position = {0, -1, -500.5f}, .scale = {500, 1, 1}};
    if (status == GPU_OK)
        status = day_add_block(game, scene, wall);
    if (status == GPU_OK) {
        scene_update(scene);
        status = day_capture_pass(game, frame, &pass);
    }
    free(scene);
    return status;
}

static gpu_status_t day_check_air(game_t *game)
{
    assert(game);
    gpu_status_t status = day_capture_air(game, &game->baseline, 0);
    if (status != GPU_OK)
        return status;
    status = day_capture_air(game, &game->candidate, 80000);
    if (status != GPU_OK)
        return status;
    /* A two-metre wall fills only the centre scanline. Compare opposite
     * azimuths on another row just outside the solar disc. */
    size_t wall = DAY_WALL_CENTRE * DAY_WALL_WIDTH + DAY_WALL_WIDTH / 2;
    size_t sky = wall + DAY_WALL_WIDTH;
    size_t row = wall + 32 * DAY_WALL_WIDTH;
    uint8_t haze = game->baseline.pixels[wall][0];
    uint8_t horizon = game->baseline.pixels[sky][0];
    uint8_t bright = game->baseline.pixels[row + 90][0];
    uint8_t dim = game->baseline.pixels[row - 90][0];
    uint8_t thin = game->candidate.pixels[wall][0];
    uint8_t dark = game->candidate.pixels[sky][0];
    printf("Atmosphere red wall %u sky %u forward %u opposite %u high wall %u sky %u\n",
           (unsigned)haze, (unsigned)horizon, (unsigned)bright, (unsigned)dim,
           (unsigned)thin, (unsigned)dark);
    bool visible = haze > 8 && horizon > haze + 16 && bright > dim + 64;
    return visible && thin <= DAY_TOLERANCE && dark <= DAY_TOLERANCE ? GPU_OK : GPU_ERR_PICTURE;
}

static bool day_is_fog_matched(const gpu_frame_t *frame, size_t row)
{
    assert(frame && row < DAY_WALL_HEIGHT);
    /* With a 90 degree vertical field of view, the wall spans two metres at depth one. */
    float offset = (float)row - (float)DAY_WALL_CENTRE;
    float height = DAY_WALL_Y_M + 2 * offset / (float)DAY_WALL_HEIGHT;
    daylight_ray_t ray = {.depth_m = 1, .start_y_m = DAY_WALL_Y_M, .end_y_m = height};
    float fog = daylight_fog(DAY_WALL_FOG_PER_M, DAY_WALL_FALLOFF_PER_M, ray);
    size_t idx = row * DAY_WALL_WIDTH + DAY_WALL_WIDTH / 2;
    uint8_t pixel = frame->pixels[idx][0];
    printf("Low altitude fog row %zu: %u expected %.2f\n", row, (unsigned)pixel,
           UINT8_MAX * color_linear_to_srgb(fog));
    return day_is_red_matched(pixel, fog);
}

static gpu_status_t day_build_scene(const game_t *game, scene_t *scene, camera_t *camera,
                                    gpu_day_case_t which)
{
    assert(game && scene && camera);
    float fog = which == GPU_DAY_DRY ? 0 : DAY_FOG_PER_M;
    scene_material_t earth = {.tint = {0.1f, 0.06f, 0.02f}, .fog_per_m = fog};
    scene_material_t white = {.tint = {1, 1, 1}};
    if (which == GPU_DAY_DIM_METAL) {
        white.ggx = true;
        white.metallic = 1;
    }
    gpu_status_t status = day_place_camera(scene, camera, DAY_EYE_HEIGHT_M);
    if (status != GPU_OK)
        return status;
    /* Keep the front edge off the camera plane. A vertex with clip W = 0
     * can corrupt depth interpolation on software WebGL implementations. */
    day_block_t land = {.material = earth, .position = {0, -2, -400.5f}, .scale = {1800, 1, 799}};
    status = day_add_block(game, scene, land);
    if (status != GPU_OK)
        return status;
    day_block_t box = {
        .material = white, .position = {0, 0, DAY_BOX_Z_M}, .scale = {1, 1, 1}
    };
    status = day_add_block(game, scene, box);
    if (status != GPU_OK)
        return status;
    scene_update(scene);
    return GPU_OK;
}

static gpu_status_t day_place_camera(scene_t *scene, camera_t *camera, float height)
{
    assert(scene && camera);
    size_t eye = NN_NONE;
    if (scene_init(scene) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (camera_init(camera, DAY_CAMERA) != CAMERA_OK)
        return GPU_ERR_SCENE;
    if (scene_add(scene, &eye, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_capture_ref(scene, &camera->node, eye) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_status_t status = scene_set_position(scene, eye, vec_make(0, height, 0));
    return status == SCENE_OK ? GPU_OK : GPU_ERR_SCENE;
}

static gpu_status_t day_add_block(const game_t *game, scene_t *scene, day_block_t block)
{
    assert(game && scene);
    size_t node = NN_NONE;
    if (scene_add(scene, &node, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_drawable(scene, node, game->block_mesh, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_material(scene, node, block.material) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_position(scene, node, block.position) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_status_t status = scene_set_scale(scene, node, block.scale);
    return status == SCENE_OK ? GPU_OK : GPU_ERR_SCENE;
}

static gpu_status_t day_capture_pass(game_t *game, gpu_frame_t *frame, const render_pass_t *pass)
{
    assert(game && frame && pass);
    if (render_draw(&game->renderer, pass) != RENDER_OK)
        return GPU_ERR_RENDER;
    if (render_read_rgba(frame->pixels[0], pass->width_px, pass->height_px) != RENDER_OK)
        return GPU_ERR_RENDER;
    return render_device_is_ok() ? GPU_OK : GPU_ERR_RENDER;
}

static bool day_is_hemisphere_lit(const gpu_frame_t *frame, float scale)
{
    assert(frame && scale > 0);
    uint8_t top = frame->pixels[DAY_TOP_Y * GPU_WIDTH + DAY_BOX_X][0];
    uint8_t side = frame->pixels[DAY_SIDE_Y * GPU_WIDTH + DAY_BOX_X][0];
    uint8_t horizon = frame->pixels[DAY_HORIZON_Y * GPU_WIDTH + DAY_HORIZON_X][0];
    daylight_colors_t colors = DAY_KEYS[1].colors;
    float expected_side = (colors.zenith.x + colors.ground.x) * 0.5f;
    printf("Hemisphere %.2fx top %u side %u horizon %u\n", scale, (unsigned)top,
           (unsigned)side, (unsigned)horizon);
    return top > side && day_is_red_matched(top, scale * colors.zenith.x) &&
           day_is_red_matched(side, scale * expected_side) &&
           day_is_red_matched(horizon, scale * colors.horizon.x);
}

static bool day_is_red_matched(uint8_t actual, float linear)
{
    float expected = UINT8_MAX * color_linear_to_srgb(linear);
    return fabsf((float)actual - expected) <= (float)DAY_TOLERANCE;
}

static double day_measure_luma(const gpu_frame_t *frame)
{
    assert(frame);
    double sum = 0;
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        sum += gpu_measure_luma(frame->pixels[i]);
    }
    return sum / (double)GPU_PIXELS;
}
