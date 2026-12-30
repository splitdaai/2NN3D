/* lights.c: known world positions on a planar receiver, viewed head on. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/color.h"

enum {
    LIGHTS_X = GPU_WIDTH / 2,
    LIGHTS_Y = GPU_HEIGHT / 2,
    LIGHTS_LEVELS = 255,
    LIGHTS_MARGIN = 2,
    LIGHTS_CENTER = 0,
    LIGHTS_CENTER_PIXEL = LIGHTS_Y * GPU_WIDTH + LIGHTS_X,
    LIGHTS_MIDDLE = 40,
    LIGHTS_EDGE = 65,
    LIGHTS_OUTSIDE = 85,
    LIGHTS_CONE = 20,
    LIGHTS_LANE = GPU_HEIGHT / 2
};
static const float LIGHTS_DEPTH_M = 2;
static const float LIGHTS_HEIGHT_M = 1;
static const float LIGHTS_RANGE_M = 2;
static const float LIGHTS_SUN_INTENSITY = 0.5f;
static const float LIGHTS_METAL_ROUGHNESS = 0.5f;
static const float LIGHTS_SKY_BLUE = 0.05f;
static const float LIGHTS_EMISSION_BLUE = 0.04f;

static const camera_cfg_t LIGHTS_CAMERA = {
    .lens = {.fov_y_rad = 1.570796327f, .near_m = 0.1f, .far_m = 20},
    .chase = {.min_length_m = 1, .terrain_samples = 1}
};

/* Render diffuse and metallic passes. Restore the original plane between tests. */
static gpu_status_t lights_check_scene(game_t *game, scene_t *scene);

/* The block's front face covers the viewport. Its normal is +Z. */
static bool lights_set_plane(game_t *game, scene_t *scene, camera_t *camera, size_t *out_plane);

/* Capture the entire plane with neutral output. */
static bool lights_draw(game_t *game, gpu_frame_t *out, const render_pass_t *pass);

/* Return one channel from the centre scanline, offset to the right. */
static int lights_read(const game_t *game, int offset, int channel);

/* Compare a pixel with a linear-light prediction, allowing for target quantization. */
static bool lights_match(const game_t *game, int offset, int channel, float linear);

/* Construct a point above the centre of the plane. */
static light_t lights_make_point(vec3_t color, float intensity);

/* Check the borrowed red point against the range window at nine positions. */
static bool lights_check_falloff(const game_t *game, const light_t *point);

/* Check the inner cone, smooth edge and exterior of the current red spot. */
static bool lights_check_spot(const game_t *game, const light_t *spot);

/* Compare all centre channels to a diffuse response with the given incident colour. */
static bool lights_check_sum(const game_t *game, vec3_t color);

/* Check that a retained zero-count pair restores the borrowed plane's sunlit bytes. */
static bool lights_check_pair(game_t *game, render_pass_t pass);

/* Check falloff, additive colour, then convert the first of two borrowed points to a spot. */
static bool lights_check_emitters(game_t *game, render_pass_t pass, light_t *pair);

/* Fill the complete uniform array over a tinted receiver on the borrowed plane. */
static bool lights_check_full(game_t *game, scene_t *scene, size_t plane, render_pass_t pass);

/* Place a small white receiver on the borrowed scene's centre scanline. */
static bool lights_place_receiver(scene_t *scene, size_t slot, float x);

/* Each receiver needs one different light, so equal counts cannot imply equal selections. */
static bool lights_check_adjacent(game_t *game, scene_t *scene, size_t plane, render_pass_t pass);

/* Compare clustered and linear draws while moving an emitter in the same borrowed list. */
static bool lights_check_clusters(game_t *game, render_pass_t pass);

/* Compare the last slot against a one-light reference through both overflow paths. */
static bool lights_check_forward(game_t *game, render_pass_t pass);

/* Follow a narrow cone across opposite screen tiles, comparing the entire framebuffer. */
static bool lights_check_tiles(game_t *game, render_pass_t pass);

/* A scaled parent with a rotated child must not waste the entire light budget. */
static bool lights_check_scaled(game_t *game, scene_t *scene, size_t plane, render_pass_t pass);

/* Project one pixel onto the plane with the fixture lens. */
static double lights_predict_radius(int offset);

/* Predict the smooth inverse-square falloff without CPU light helpers. */
static double lights_predict_gain(double radius);

/* Include the Lambert cosine of the light incident at this radial offset. */
static double lights_predict_diffuse(double radius);

/* Predict smoothstep from the borrowed spot's half angles in double precision. */
static double lights_predict_cone(const light_t *spot, double radius);

/* Predict the two emitter channels and the unlit blue component at one offset. */
static bool lights_check_sample(const game_t *game, const light_t *spot, int offset);

/* Predict both emitter channels and the unlit blue component on a white metal. */
static bool lights_check_response(const game_t *game, const light_t *spot);

/* Check a white conductor under overlapping red point and green spot emitters. */
static bool lights_check_metal(game_t *game, scene_t *scene, size_t plane, render_pass_t pass);

gpu_status_t gpu_check_lights(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    scene_t *scene = calloc(1, sizeof(*scene));
    if (scene == NULL)
        return GPU_ERR_ALLOC;
    gpu_status_t status = lights_check_scene(game, scene);
    free(scene);
    printf("%s local lights and empty view\n", status == GPU_OK ? "PASS" : "FAIL");
    return status;
}

static gpu_status_t lights_check_scene(game_t *game, scene_t *scene)
{
    assert(game != NULL && scene != NULL);
    camera_t camera = {0};
    render_pass_t pass = {
        .scene = scene, .camera = &camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.tone = RENDER_TONE_NONE, .exposure = 1}
    };
    size_t plane = 0;
    if (!lights_set_plane(game, scene, &camera, &plane))
        return GPU_ERR_SCENE;
    if (!lights_check_pair(game, pass))
        return GPU_ERR_PICTURE;
    if (!lights_check_clusters(game, pass))
        return GPU_ERR_PICTURE;
    if (!lights_check_forward(game, pass) || !lights_check_tiles(game, pass))
        return GPU_ERR_PICTURE;
    if (!lights_check_scaled(game, scene, plane, pass))
        return GPU_ERR_PICTURE;
    if (!lights_set_plane(game, scene, &camera, &plane))
        return GPU_ERR_SCENE;
    if (!lights_check_full(game, scene, plane, pass))
        return GPU_ERR_PICTURE;
    if (!lights_check_metal(game, scene, plane, pass))
        return GPU_ERR_PICTURE;
    pass.force_rgba8 = true;
    if (!lights_check_metal(game, scene, plane, pass))
        return GPU_ERR_PICTURE;
    return lights_check_adjacent(game, scene, plane, pass) ? GPU_OK : GPU_ERR_PICTURE;
}

static bool lights_set_plane(game_t *game, scene_t *scene, camera_t *camera, size_t *out_plane)
{
    assert(game != NULL && scene != NULL && camera != NULL && out_plane != NULL);
    size_t plane = 0;
    scene_material_t white = {.tint = {1, 1, 1}};
    if (gpu_scene_init(scene, camera, game) != GPU_OK)
        return false;
    camera->cfg = LIGHTS_CAMERA;
    if (scene_add(scene, &plane, NN_NONE) != SCENE_OK)
        return false;
    if (scene_set_drawable(scene, plane, game->block_mesh, game->white) != SCENE_OK)
        return false;
    if (scene_set_material(scene, plane, white) != SCENE_OK)
        return false;
    vec3_t center = vec_make(0, -3, -LIGHTS_DEPTH_M - 0.5f);
    if (scene_set_position(scene, plane, center) != SCENE_OK)
        return false;
    if (scene_set_scale(scene, plane, vec_make(8, 3, 1)) != SCENE_OK)
        return false;
    scene_update(scene);
    *out_plane = plane;
    return true;
}

static bool lights_draw(game_t *game, gpu_frame_t *out, const render_pass_t *pass)
{
    assert(game != NULL && out != NULL && pass != NULL);
    if (render_draw(&game->renderer, pass) != RENDER_OK)
        return false;
    if (render_read_rgba(out->pixels[0], GPU_WIDTH, GPU_HEIGHT) != RENDER_OK)
        return false;
    return render_device_is_ok();
}

static int lights_read(const game_t *game, int offset, int channel)
{
    return game->candidate.pixels[LIGHTS_CENTER_PIXEL + offset][channel];
}

static bool lights_match(const game_t *game, int offset, int channel, float linear)
{
    if (!game->renderer.scene_target.floating)
        linear = roundf(linear * (float)LIGHTS_LEVELS) / (float)LIGHTS_LEVELS;
    float expected = color_linear_to_srgb(linear) * (float)LIGHTS_LEVELS;
    int actual = lights_read(game, offset, channel);
    if (fabsf(expected - (float)actual) <= (float)LIGHTS_MARGIN)
        return true;
    printf("Offset %d channel %d expected %.2f, got %d\n", offset, channel, expected, actual);
    return false;
}

static light_t lights_make_point(vec3_t color, float intensity)
{
    return (light_t){
        .position.z = LIGHTS_HEIGHT_M - LIGHTS_DEPTH_M,
        .color = color, .intensity = intensity, .range_m = LIGHTS_RANGE_M
    };
}

static bool lights_check_falloff(const game_t *game, const light_t *point)
{
    assert(game && point);
    int peak = lights_read(game, LIGHTS_CENTER, 0);
    int middle = lights_read(game, LIGHTS_MIDDLE, 0);
    int edge = lights_read(game, LIGHTS_EDGE, 0);
    int outside = lights_read(game, LIGHTS_OUTSIDE, 0);
    printf("Point red samples %d %d %d %d\n", peak, middle, edge, outside);
    if (!(peak > middle && middle > edge && edge > 0 && outside == 0))
        return false;
    static const int offsets[] = {0, 16, 30, 40, 56, 65, 73, 78, 85};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        double r = lights_predict_radius(offsets[i]);
        double red = point->intensity * lights_predict_diffuse(r);
        if (!lights_match(game, offsets[i], 0, (float)red))
            return false;
    }
    return true;
}

static bool lights_check_spot(const game_t *game, const light_t *spot)
{
    assert(game && spot);
    static const int samples[] = {0, 21, 29, 37, 46, 60};
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        double radius = lights_predict_radius(samples[i]);
        double peak = spot->intensity * lights_predict_diffuse(radius);
        double red = peak * lights_predict_cone(spot, radius);
        if (!lights_match(game, samples[i], 0, (float)red))
            return false;
    }
    return true;
}

static bool lights_check_sum(const game_t *game, vec3_t color)
{
    assert(game != NULL);
    float gain = (float)lights_predict_diffuse(lights_predict_radius(0));
    return lights_match(game, 0, 0, gain * color.x) && lights_match(game, 0, 1, gain * color.y) &&
           lights_match(game, 0, 2, gain * color.z);
}

static bool lights_check_pair(game_t *game, render_pass_t pass)
{
    assert(game && !pass.local_lights.count);
    light_t pair[] = {
        lights_make_point(vec_make(1, 0, 0.5f), 0.5f),
        lights_make_point(vec_make(0, 1, 0.5f), 0.25f)
    };
    pass.env.light_dir = vec_make(0, 0, -1);
    pass.env.sun_color = vec_make(1, 1, 1);
    pass.env.sun_intensity = LIGHTS_SUN_INTENSITY;
    if (!lights_draw(game, &game->baseline, &pass))
        return false;
    if (game->baseline.pixels[LIGHTS_CENTER_PIXEL][0] == 0)
        return false;
    if (!lights_check_emitters(game, pass, pair))
        return false;
    /* A retained list must be ignored with zero count, even when the entry is invalid. */
    pair[0].range_m = 0;
    pass.local_lights.lights = pair;
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    return memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
}

static bool lights_check_emitters(game_t *game, render_pass_t pass, light_t *pair)
{
    assert(game && pair && !pass.local_lights.lights);
    pass.env.sun_intensity = 0;
    pass.local_lights.count = 1;
    if (render_draw(&game->renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.local_lights.lights = pair;
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    if (!lights_check_falloff(game, pair))
        return false;
    pass.local_lights.count = 2;
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    vec3_t red = vec_scale(pair[0].color, pair[0].intensity);
    vec3_t green = vec_scale(pair[1].color, pair[1].intensity);
    if (!lights_check_sum(game, vec_add(red, green)))
        return false;
    pass.local_lights.count = 1;
    pair[0].type = LIGHT_SPOT;
    pair[0].direction = vec_make(0, 0, -1e-30f);
    pair[0].inner_rad = atanf(0.5f);
    pair[0].outer_rad = atanf(1);
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    return lights_check_spot(game, pair);
}

static bool lights_check_full(game_t *game, scene_t *scene, size_t plane, render_pass_t pass)
{
    assert(game && scene && plane < scene->count);
    scene_material_t material = {.tint = {0.25f, 0.5f, 1}};
    if (scene_set_material(scene, plane, material) != SCENE_OK)
        return false;
    light_t lamps[LIGHTS_PER_DRAW] = {0};
    /* Intensity grows with the slot. Sum of 1..K is K(K+1)/2. */
    float divisor = (float)(LIGHTS_PER_DRAW * (LIGHTS_PER_DRAW + 1));
    for (size_t i = 0; i < LIGHTS_PER_DRAW; i++)
        lamps[i] = lights_make_point(vec_make(1, 1, 1), (float)(i + 1) / divisor);
    pass.local_lights = (light_list_t){.lights = lamps, .count = LIGHTS_PER_DRAW};
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    return lights_check_sum(game, vec_scale(material.tint, 0.5f));
}

static bool lights_place_receiver(scene_t *scene, size_t slot, float x)
{
    assert(scene && slot < scene->count);
    scene_material_t white = {.tint = {1, 1, 1}};
    if (scene_set_material(scene, slot, white) != SCENE_OK)
        return false;
    if (scene_set_position(scene, slot, vec_make(x, -0.25f, -2.25f)) != SCENE_OK)
        return false;
    return scene_set_scale(scene, slot, vec_make(0.5f, 0.25f, 0.5f)) == SCENE_OK;
}

static bool lights_check_adjacent(game_t *game, scene_t *scene, size_t plane, render_pass_t pass)
{
    assert(game && scene && plane < scene->count);
    static const light_t lamps[] = {
        {.position = {-2, 0, -1.5f}, .color = {1, 0, 0}, .intensity = 0.25f, .range_m = 1},
        {.position = {2, 0, -1.5f}, .color = {0, 1, 0}, .intensity = 0.25f, .range_m = 1}
    };
    size_t other = NN_NONE;
    if (scene_add(scene, &other, NN_NONE) != SCENE_OK)
        return false;
    if (scene_set_drawable(scene, other, game->block_mesh, game->white) != SCENE_OK)
        return false;
    if (!lights_place_receiver(scene, plane, lamps[0].position.x))
        return false;
    if (!lights_place_receiver(scene, other, lamps[1].position.x))
        return false;
    scene_update(scene);
    pass.local_lights = (light_list_t){.lights = lamps, .count = sizeof(lamps) / sizeof(*lamps)};
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    return lights_read(game, -LIGHTS_LANE, 0) > 0 && lights_read(game, -LIGHTS_LANE, 1) == 0 &&
           lights_read(game, LIGHTS_LANE, 0) == 0 && lights_read(game, LIGHTS_LANE, 1) > 0;
}

static bool lights_check_clusters(game_t *game, render_pass_t pass)
{
    assert(game);
    static light_t lamps[LIGHT_CLUSTER_MAX + 1];
    for (size_t i = 0; i <= LIGHT_CLUSTER_MAX; i++) {
        lamps[i] = lights_make_point(vec_make(0, 0, 1), 1);
        lamps[i].position.x = 100 + (float)i;
    }
    const size_t last = LIGHT_CLUSTER_MAX - 1;
    lamps[last] = lights_make_point(vec_make(1, 0, 0), 1);
    pass.local_lights.lights = lamps;
    for (size_t i = 0; i < 2; ++i) {
        /* The extra out-of-range lamp forces a linear scan of the same visible lights. */
        pass.local_lights.count = LIGHT_CLUSTER_MAX + 1;
        if (!lights_draw(game, &game->baseline, &pass))
            return false;
        pass.local_lights.count--;
        if (!lights_draw(game, &game->candidate, &pass) ||
            !game->renderer.light_clusters.queries ||
            game->renderer.light_clusters.candidates >= LIGHT_CLUSTER_MAX ||
            memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) ||
            !game->candidate.pixels[LIGHTS_CENTER_PIXEL][i])
            return false;
        lamps[last].position.x = 500;
        lamps[0] = lights_make_point(vec_make(0, 1, 0), 1);
    }
    return true;
}

static bool lights_check_forward(game_t *game, render_pass_t pass)
{
    assert(game && !pass.local_lights.count);
    static light_t lamps[LIGHT_CLUSTER_MAX + 1];
    light_t red = lights_make_point(vec_make(1, 0, 0), 1);
    light_t dark = lights_make_point(vec_zero(), 0);
    for (size_t i = 0; i <= LIGHT_CLUSTER_MAX; ++i)
        lamps[i] = dark;
    pass.local_lights = (light_list_t){.lights = &red, .count = 1};
    if (!lights_draw(game, &game->baseline, &pass) ||
        !game->baseline.pixels[LIGHTS_CENTER_PIXEL][0])
        return false;
    pass.clustered_lights = true;
    pass.local_lights.lights = lamps;
    /* The fifteenth overlapping lamp fills a cluster, the sixteenth forces a full scan. */
    static const size_t sizes[] = {LIGHTS_PER_DRAW + 1, 15, 16, LIGHT_CLUSTER_MAX};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        pass.local_lights.count = sizes[i];
        lamps[sizes[i] - 1] = red;
        if (!lights_draw(game, &game->candidate, &pass) || game->renderer.light_clusters.queries ||
            memcmp(&game->candidate, &game->baseline, sizeof(game->candidate)))
            return false;
        lamps[sizes[i] - 1] = dark;
    }
    pass.local_lights.count = LIGHT_CLUSTER_MAX + 1;
    lamps[0] = red;
    return lights_draw(game, &game->candidate, &pass) && game->renderer.light_clusters.queries &&
           memcmp(&game->candidate, &game->baseline, sizeof(game->candidate)) == 0;
}

static bool lights_check_tiles(game_t *game, render_pass_t pass)
{
    assert(game && !pass.local_lights.count);
    static light_t lamps[LIGHT_CLUSTER_MAX];
    for (size_t i = 0; i < LIGHT_CLUSTER_MAX; ++i)
        lamps[i] = (light_t){.position = {0, 0, -200}, .range_m = 1};
    light_t *spot = &lamps[LIGHT_CLUSTER_MAX - 1];
    *spot = (light_t){.type = LIGHT_SPOT, .color = {1, 1, 0}, .intensity = 0.05f, .range_m = 0.4f,
                      .direction = {0, 0, -1}, .inner_rad = 0.3f, .outer_rad = 0.6f};
    for (size_t i = 0; i < 2; ++i) {
        spot->position = i ? vec_make(2, 1, -1.8f) : vec_make(-2, -1, -1.8f);
        pass.local_lights = (light_list_t){.lights = spot, .count = 1};
        pass.clustered_lights = false;
        if (!lights_draw(game, &game->baseline, &pass))
            return false;
        pass.local_lights = (light_list_t){.lights = lamps, .count = LIGHT_CLUSTER_MAX};
        pass.clustered_lights = true;
        if (!lights_draw(game, &game->candidate, &pass) ||
            memcmp(&game->baseline, &game->candidate, sizeof(game->candidate)))
            return false;
    }
    return game->candidate.pixels[LIGHTS_CENTER_PIXEL + 45 * GPU_WIDTH + 90][0] != 0;
}

static bool lights_check_scaled(game_t *game, scene_t *scene, size_t plane, render_pass_t pass)
{
    assert(game && scene && plane < scene->count);
    mat4_t parent = mat_identity();
    if (scene_world(scene, &parent, plane) != SCENE_OK)
        return false;
    if (scene_set_local(scene, plane, mat_mul(parent, mat_rotate_z(0.4f))) != SCENE_OK)
        return false;
    scene_update(scene);
    /* The scaled sphere reaches eight local radii. Nearer emitters stop at 8.3. */
    vec3_t center = mat_translation(parent);
    float radius = game->block_mesh.radius_m;
    light_t list[LIGHTS_PER_DRAW + 1] = {0};
    for (size_t i = 0; i < LIGHTS_PER_DRAW; i++) {
        list[i] = (light_t){
            .position = {center.x, center.y, center.z + 8.4f * radius},
            .color = {0, 1, 0}, .intensity = 1, .range_m = 0.1f * radius
        };
    }
    list[LIGHTS_PER_DRAW] = (light_t){
        .position = {center.x, center.y, center.z + 10 * radius},
        .color = {1, 0, 0}, .intensity = 200, .range_m = 20 * radius
    };
    pass.local_lights = (light_list_t){.lights = &list[LIGHTS_PER_DRAW], .count = 1};
    if (!lights_draw(game, &game->baseline, &pass))
        return false;
    pass.local_lights = (light_list_t){.lights = list, .count = LIGHTS_PER_DRAW + 1};
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    int before = game->baseline.pixels[LIGHTS_CENTER_PIXEL][0];
    printf("Scaled light, centre red %d with distant light alone, %d with full list\n",
           before, lights_read(game, 0, 0));
    return before > 0 && memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
}

static double lights_predict_radius(int offset)
{
    double height = 2 * LIGHTS_DEPTH_M * tan(0.5 * LIGHTS_CAMERA.lens.fov_y_rad);
    return hypot((double)offset + 0.5, 0.5) * height / (double)GPU_HEIGHT;
}

static double lights_predict_gain(double radius)
{
    double squared = LIGHTS_HEIGHT_M * LIGHTS_HEIGHT_M + radius * radius;
    double ratio = squared / (LIGHTS_RANGE_M * LIGHTS_RANGE_M);
    double window = fmax(0, 1 - ratio * ratio);
    return window * window / squared;
}

static double lights_predict_diffuse(double radius)
{
    return lights_predict_gain(radius) * LIGHTS_HEIGHT_M / hypot(LIGHTS_HEIGHT_M, radius);
}

static double lights_predict_cone(const light_t *spot, double radius)
{
    assert(spot && spot->type == LIGHT_SPOT);
    double inner = cos(spot->inner_rad);
    double outer = cos(spot->outer_rad);
    double cosine = LIGHTS_HEIGHT_M / hypot(LIGHTS_HEIGHT_M, radius);
    double ramp = fmin(1, fmax(0, (cosine - outer) / (inner - outer)));
    return ramp * ramp * (3 - 2 * ramp);
}

static bool lights_check_metal(game_t *game, scene_t *scene, size_t plane, render_pass_t pass)
{
    assert(game && scene && plane < scene->count);
    scene_material_t m = scene_material_default();
    m.metallic = 1;
    m.roughness = LIGHTS_METAL_ROUGHNESS;
    m.emissive = vec_make(0, 0, 1);
    m.emissive_strength = LIGHTS_EMISSION_BLUE;
    pass.env.sky_ambient = vec_make(0, 0, LIGHTS_SKY_BLUE);
    light_t point = lights_make_point(vec_make(1, 0, 0), 0.125f);
    light_t pair[] = {point, point};
    pair[1].color = vec_make(0, 1, 0);
    pair[1].type = LIGHT_SPOT;
    pair[1].direction = vec_make(0, 0, -1e30f);
    pair[1].inner_rad = atanf(0.25f);
    pair[1].outer_rad = atanf(0.75f);
    pass.local_lights = (light_list_t){.lights = pair, .count = 2};
    if (scene_set_material(scene, plane, m) != SCENE_OK)
        return false;
    if (!lights_draw(game, &game->candidate, &pass))
        return false;
    printf("Metal point and spot RGB %d %d %d, edge %d %d\n", lights_read(game, 0, 0),
           lights_read(game, 0, 1), lights_read(game, 0, 2), lights_read(game, LIGHTS_CONE, 0),
           lights_read(game, LIGHTS_CONE, 1));
    if (!lights_check_response(game, &pair[1]))
        return false;
    pass.clustered_lights = true;
    return lights_draw(game, &game->baseline, &pass) &&
           memcmp(&game->candidate, &game->baseline, sizeof(game->candidate)) == 0;
}

static bool lights_check_sample(const game_t *game, const light_t *spot, int offset)
{
    assert(game && spot);
    double radius = lights_predict_radius(offset);
    /* White metal has Fresnel 1 and no diffuse. Use the half angle directly
     * and the correlated Smith term in tan(theta) form. */
    double light = radius / LIGHTS_HEIGHT_M;
    double view = radius / LIGHTS_DEPTH_M;
    double half_angle = 0.5 * (atan(light) + atan(view));
    double alpha = LIGHTS_METAL_ROUGHNESS * LIGHTS_METAL_ROUGHNESS;
    double d = 1 - (1 - alpha * alpha) * pow(cos(half_angle), 2);
    double smith = 2 / (hypot(1, alpha * light) + hypot(1, alpha * view));
    double response = alpha * alpha * smith * hypot(1, view) / (4 * d * d);
    double point = spot->intensity * lights_predict_gain(radius) * response;
    double green = point * lights_predict_cone(spot, radius);
    float blue = LIGHTS_SKY_BLUE + LIGHTS_EMISSION_BLUE;
    return lights_match(game, offset, 0, (float)point) &&
           lights_match(game, offset, 1, (float)green) && lights_match(game, offset, 2, blue);
}

static bool lights_check_response(const game_t *game, const light_t *spot)
{
    /* Keep the faint samples clear of RGBA8 rounding boundaries. */
    static const int samples[] = {0, 8, 12, 16, 20, 31, 37, 45, 65, 85};
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        if (!lights_check_sample(game, spot, samples[i]))
            return false;
    }
    return true;
}
