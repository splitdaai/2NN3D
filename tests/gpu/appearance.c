/* Compare actual output pixels from the same quad as an object and as a streamed prop. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum {
    APPEARANCE_CENTRE = GPU_HEIGHT / 2 * GPU_WIDTH + GPU_WIDTH / 2,
    APPEARANCE_TOLERANCE = 2
};

typedef struct {
    game_t *game;
    gpu_quad_t quad;
    appearance_t view;
    render_pass_t pass;
    light_t lamp;
    instance_t item;
    instance_cell_t cell;
    render_batch_t batch;
} appearance_test_t;

/* Read the centre of the surface after output conversion. NULL means draw or read failure. */
static const uint8_t *appearance_sample(appearance_test_t *test, gpu_frame_t *out);

/* Compare RGB allowing output quantization. A missing capture always fails. */
static bool appearance_matches(const uint8_t *a, const uint8_t *b);

/* Check neutral defaults, a local replacement, wet-only tint and moving ripples. */
static bool appearance_surfaces(appearance_test_t *test);

/* Check contrast pivot, greyscale, invalid settings and restoration on the next view. */
static bool appearance_output(appearance_test_t *test);

/* Isolate the specular response using a black dielectric under sun and sky in turn. */
static bool appearance_specular(appearance_test_t *test);

/* Check GGX parity under a local emitter and remove it in the following pass. */
static bool appearance_props(appearance_test_t *test);

/* Remove local illumination and reject a malformed instance material. */
static bool appearance_unlit(appearance_test_t *test);

gpu_status_t gpu_check_appearance(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    appearance_test_t *test = calloc(1, sizeof(*test));
    if (!test)
        return GPU_ERR_ALLOC;
    test->game = game;
    test->view = appearance_default();
    test->pass = (render_pass_t){
        .scene = &test->quad.scene, .camera = &test->quad.camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {0, 0, -1}, .sun_color = {1, 1, 1}, .sun_intensity = 1,
                .exposure = 0.5f, .tone = RENDER_TONE_NONE}
    };
    gpu_status_t status = gpu_quad_init(&test->quad, game, (vec3_t){2, 1, -3});
    if (status == GPU_OK && !appearance_surfaces(test)) {
        fprintf(stderr, "appearance: unexpected response, override or water shading\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK && !appearance_output(test)) {
        fprintf(stderr, "appearance: output controls or restoration failed\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK && !appearance_specular(test)) {
        fprintf(stderr, "appearance: unexpected sun or sky reflectance\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK && !appearance_props(test)) {
        fprintf(stderr, "appearance: streamed prop lighting differs from the object\n");
        status = GPU_ERR_PICTURE;
    }
    mesh_deinit(&test->quad.mesh);
    free(test);
    return status;
}

static const uint8_t *appearance_sample(appearance_test_t *test, gpu_frame_t *out)
{
    if (gpu_read_pass(&test->game->renderer, out, &test->pass) != GPU_OK)
        return NULL;
    return out->pixels[APPEARANCE_CENTRE];
}

static bool appearance_matches(const uint8_t *a, const uint8_t *b)
{
    if (!a || !b)
        return false;
    for (size_t i = 0; i < GPU_RGB; i++) {
        if (abs(a[i] - b[i]) > APPEARANCE_TOLERANCE)
            return false;
    }
    return true;
}

static bool appearance_surfaces(appearance_test_t *test)
{
    gpu_quad_t *quad = &test->quad;
    gpu_frame_t *candidate = &test->game->candidate;
    scene_material_t mat = {.tint = {1, 0.5f, 0.25f}};
    if (scene_set_material(&quad->scene, quad->surface, mat) != SCENE_OK)
        return false;
    const uint8_t *plain = appearance_sample(test, &test->game->baseline);
    if (!plain || plain[0] < 180 || plain[2] > 110)
        return false;
    test->pass.appearance = &test->view;
    if (!appearance_matches(plain, appearance_sample(test, candidate)))
        return false;
    test->view.surface.albedo = 0.25f;
    const uint8_t *dim = appearance_sample(test, candidate);
    if (!dim || dim[0] + 60 >= plain[0])
        return false;
    mat.override_surface = true;
    mat.surface = appearance_default().surface;
    test->view.water.tint.x = 0;
    if (scene_set_material(&quad->scene, quad->surface, mat) != SCENE_OK ||
        !appearance_matches(plain, appearance_sample(test, candidate)))
        return false;
    mat.water = true;
    if (scene_set_material(&quad->scene, quad->surface, mat) != SCENE_OK)
        return false;
    const uint8_t *wet = appearance_sample(test, candidate);
    if (!wet || wet[0] > APPEARANCE_TOLERANCE || wet[1] < 130)
        return false;
    test->view.water.tint.x = 1;
    test->view.water.ripple = 1;
    test->pass.env.light_dir.x = 1;
    const uint8_t *first = appearance_sample(test, &test->game->baseline);
    test->pass.time_s = MAT_PI;
    const uint8_t *second = appearance_sample(test, candidate);
    return first && second && second[0] > first[0] + 40;
}

static bool appearance_output(appearance_test_t *test)
{
    gpu_frame_t *candidate = &test->game->candidate;
    test->pass.env.light_dir.x = 0;
    test->view = appearance_default();
    test->view.image.saturation = 0;
    const uint8_t *grey = appearance_sample(test, candidate);
    if (!grey || grey[0] < 100 || grey[0] != grey[1] || grey[1] != grey[2])
        return false;
    test->view.image.contrast = 0;
    const uint8_t pivot[] = {118, 118, 118};
    if (!appearance_matches(pivot, appearance_sample(test, candidate)))
        return false;
    test->view.image.contrast = NAN;
    if (render_draw(&test->game->renderer, &test->pass) != RENDER_ERR_ARG)
        return false;
    test->pass.appearance = NULL;
    const uint8_t restored[] = {188, 137, 99};
    return appearance_matches(restored, appearance_sample(test, candidate));
}

static bool appearance_specular(appearance_test_t *test)
{
    gpu_frame_t *candidate = &test->game->candidate;
    scene_material_t mat = scene_material_default();
    mat.tint = vec_zero();
    if (scene_set_material(&test->quad.scene, test->quad.surface, mat) != SCENE_OK)
        return false;
    test->view = appearance_default();
    test->pass.appearance = &test->view;
    test->view.surface.dielectric_f0 = 0.5f;
    /* At normal incidence a fully rough GGX surface returns F0 / 4 from the sun.
     * Half exposure gives 0.0625 linear, or about 71 in sRGB. */
    const uint8_t rough[] = {71, 71, 71};
    if (!appearance_matches(rough, appearance_sample(test, candidate)))
        return false;
    test->view.surface.roughness = 0.65f;
    const uint8_t *glossy = appearance_sample(test, candidate);
    if (!glossy || glossy[0] < 145)
        return false;
    test->view.lighting.sun = 0;
    test->pass.env.sky_ambient = (vec3_t){1, 1, 1};
    const uint8_t sky[] = {137, 137, 137};
    if (!appearance_matches(sky, appearance_sample(test, candidate)))
        return false;
    test->view.lighting.sky = 0;
    const uint8_t black[] = {0, 0, 0};
    bool dark = appearance_matches(black, appearance_sample(test, candidate));
    test->pass.env.sky_ambient = vec_zero();
    return dark;
}

static bool appearance_props(appearance_test_t *test)
{
    gpu_quad_t *quad = &test->quad;
    gpu_frame_t *candidate = &test->game->candidate;
    scene_material_t mat = scene_material_default();
    mat.tint = (vec3_t){1, 0.5f, 0.25f};
    if (scene_set_material(&quad->scene, quad->surface, mat) != SCENE_OK)
        return false;
    test->lamp = (light_t){
        .type = LIGHT_POINT, .position = {0, 0, -2}, .intensity = 1,
        .color = {1, 1, 1}, .range_m = 5
    };
    test->view = appearance_default();
    test->view.lighting.light_props = true;
    test->view.lighting.sun = 0;
    test->view.surface.roughness = 0.7f;
    test->view.surface.dielectric_f0 = 0.25f;
    test->pass.appearance = &test->view;
    test->pass.local_lights = (light_list_t){.lights = &test->lamp, .count = 1};
    const uint8_t *mesh = appearance_sample(test, &test->game->baseline);
    if (!mesh || mesh[0] < 150 || scene_set_visible(&quad->scene, quad->surface, false) != SCENE_OK)
        return false;
    test->item = (instance_t){.scale = 1, .tint = mat.tint};
    test->cell = (instance_cell_t){.count = 1, .max_scale = 1};
    mat.tint = (vec3_t){1, 1, 1};
    test->batch = (render_batch_t){
        .mesh = quad->mesh, .texture = test->game->white, .material = mat,
        .instances = &test->item, .count = 1, .cells = &test->cell, .cell_count = 1
    };
    test->pass.batches = &test->batch;
    test->pass.batch_count = 1;
    if (!appearance_matches(mesh, appearance_sample(test, candidate)))
        return false;
    return appearance_unlit(test);
}

static bool appearance_unlit(appearance_test_t *test)
{
    gpu_frame_t *candidate = &test->game->candidate;
    const uint8_t black[] = {0, 0, 0};
    test->view.lighting.local = 0;
    if (!appearance_matches(black, appearance_sample(test, candidate)))
        return false;
    test->view.lighting.local = 1;
    test->pass.local_lights = (light_list_t){0};
    if (!appearance_matches(black, appearance_sample(test, candidate)))
        return false;
    test->batch.material.roughness = NAN;
    return render_draw(&test->game->renderer, &test->pass) == RENDER_ERR_ARG;
}
