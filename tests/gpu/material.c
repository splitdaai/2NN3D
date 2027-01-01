/* Controlled GGX samples on a front-facing plane and one authored texture set. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/color.h"
#include "nn3d/gltf_gpu.h"
#include "nn3d/mesh_gpu.h"

enum {
    MATERIAL_QUAD_DISTANCE = 3,
    MATERIAL_CENTER = GPU_WIDTH * (GPU_HEIGHT / 2) + GPU_WIDTH / 2,
    MATERIAL_OFFSET = 112,
    MATERIAL_AWAY = MATERIAL_CENTER + MATERIAL_OFFSET,
    MATERIAL_PROBE_OFFSET = 74,
    MATERIAL_PROBE_RIGHT = MATERIAL_CENTER + MATERIAL_PROBE_OFFSET,
    MATERIAL_PROBE_LEFT = MATERIAL_CENTER - MATERIAL_PROBE_OFFSET - 1,
    MATERIAL_TILT_PX = 39,
    MATERIAL_REFERENCE_TOLERANCE = 2,
    MATERIAL_LAMBERT_TOLERANCE = 4,
    MATERIAL_LAMBERT_MIN = 186,
    MATERIAL_LAMBERT_MAX = 189,
    MATERIAL_HALF_LINEAR = 188,
    MATERIAL_QUARTER_LINEAR = 137,
    MATERIAL_TRIANGLE_SLOTS = 2,
    MATERIAL_MIN_AUTHORED_PIXELS = 1000,
    MATERIAL_OCCLUSION_RED = 11,
    MATERIAL_PROBE_POSITIVE_Z = 4
};

static const float MATERIAL_POLISHED = 0.2f;
static const float MATERIAL_F0 = 0.04f;
static const float MATERIAL_HALF = 0.5f;
/* Projected solid angle of the +Z face divided by pi: 4 atan(1/sqrt(2)) / (pi sqrt(2)). */
static const float MATERIAL_FACE_IRRADIANCE = 0.554126f;
/* Allow for finite integration samples and interpolation on the 8-pixel diffuse face. */
static const float MATERIAL_FACE_TOLERANCE = 0.05f;
static const float MATERIAL_REFERENCE_LIGHT = 24;
static const float MATERIAL_BYTE = 255;
static const vec3_t MATERIAL_GRAZING = {-1, 0, -0.2f};
static const scene_material_t MATERIAL_REFERENCE = {
    .ggx = true, .tint = {0.06f, 0.06f, 0.06f}, .metallic = 0.4f, .roughness = 0.45f
};

enum {
    MATERIAL_FLAT,
    MATERIAL_TILT_X,
    MATERIAL_TILT_Y,
    MATERIAL_SMOOTH,
    MATERIAL_DIELECTRIC,
    MATERIAL_GENERATED,
    MATERIAL_BASE = MATERIAL_GENERATED,
    MATERIAL_PACKED,
    MATERIAL_NORMAL,
    MATERIAL_MAPS
};

typedef struct {
    gpu_quad_t quad;
    mesh_t mirrored;
    mesh_t reflected;
    texture_t maps[MATERIAL_MAPS];
    gltf_asset_t *triangle;
    gltf_gpu_t *upload;
    render_pass_t pass;
} material_test_t;

typedef struct {
    const char *name;
    bool enabled;
    float roughness;
    float strength;
    float intensity;
    float red;
    float blue;
    float left_red;
} material_probe_sample_t;

/* Set up the fixture once and compare the standard and forced RGBA8 paths. */
static gpu_status_t material_check_paths(material_test_t *test, game_t *game);

/* Build the front-facing plane and its camera. The caller releases partial resources. */
static bool material_init(material_test_t *test, game_t *game);

/* Upload single-texel linear fixtures and load authored data with the proper transfer. */
static bool material_load_maps(material_test_t *test);

/* Reject short buffers and invalid image descriptors without creating a texture. */
static bool material_check_upload(void);

/* Submit the current material and read back one full display image. */
static bool material_read(material_test_t *test, renderer_t *renderer, gpu_frame_t *frame,
                          scene_material_t material);

/* Require byte-identical frames and check selection. NULL expects the general program. */
static bool material_compare_variant(material_test_t *test, game_t *game,
                                     scene_material_t material, const render_variant_t *expected);

/* Toggle a second, differently shaded surface and check the visible queue decision. */
static bool material_check_mixed(material_test_t *test, game_t *game);

/* Check each map fallback independently and reuse cached programs across scalar changes. */
static bool material_check_variants(material_test_t *test, game_t *game);

/* Check the rough dielectric against Lambert and return its centre red sample. */
static bool material_check_dielectric(material_test_t *test, game_t *game, int *out_rough);

/* Compare each RGB channel against the white reference without display clipping. */
static bool material_is_bounded(const gpu_frame_t *sample, const gpu_frame_t *reference);

/* Check a second direct lobe and the loss of diffuse under transmission. */
static bool material_check_layers(material_test_t *test, game_t *game);

/* Check the split probe reflected by the coat alone on a borrowed black metal fixture. */
static bool material_check_coat_probe(material_test_t *test, game_t *game);

/* Check the opposite cube face through glass with the reflection probe already active. */
static bool material_check_glass(material_test_t *test, game_t *game);

/* Compare smooth and rough metals, normal decoding and both packed channels. */
static bool material_check_direct(material_test_t *test, game_t *game);

/* Check the side of each highlight on standard, mirrored-UV and reflected planes. */
static bool material_check_directions(material_test_t *test, game_t *game);

/* Read both axes on a borrowed quad. A negative scale reverses model handedness. */
static bool material_check_axes(material_test_t *test, game_t *game, mesh_t mesh, float scale_x);

/* Evaluate the red channel at the centre of the off-axis pixel using the camera lens. */
static int material_reference_code(float fov_y_rad, float exposure);

/* Check an unclipped grazing sample before restoring the original light. */
static bool material_check_reference(material_test_t *test, game_t *game);

/* Compare the authored base texture with and without its packed and normal maps. */
static bool material_check_authored(material_test_t *test, game_t *game);

/* Compare the packed maps to the polished metal frame and rough dielectric sample. */
static bool material_check_packed(material_test_t *test, game_t *game, int rough);

/* Check flat specular sky, emission with no direct light and the authored maps. */
static bool material_check_indirect(material_test_t *test, game_t *game);

/* Check packed occlusion and cube reflections without altering the light fixtures. */
static bool material_check_environment(material_test_t *test, game_t *game);

/* Repeat the indirect effects on the program selected by a populated light list. */
static bool material_check_lit_environment(material_test_t *test, game_t *game);

/* Check that the packed red channel darkens diffuse and specular ambient but spares emission. */
static bool material_check_occlusion(material_test_t *test, game_t *game);

/* Check that AO leaves the sun and an in-range point unchanged, using separate channels. */
static bool material_check_direct_occlusion(material_test_t *test, game_t *game);

/* Check fallback, reflection direction, blur, blend and intensity on a white metal. */
static bool material_check_reflection(material_test_t *test, game_t *game);

/* Sample each probe setting without owning or changing the cubemap itself. */
static bool material_sample_probe(material_test_t *test, game_t *game, const skybox_t *probe);

/* Sample both sides of a cube face edge at the 2-by-2 mip. */
static bool material_check_probe_edge(material_test_t *test, game_t *game, const skybox_t *probe);

/* Compare filtered sky energy with analytic diffuse and single-scatter GGX limits. */
static bool material_check_lighting(material_test_t *test, game_t *game, skybox_t *probe);

/* Verify that polished metal preserves left/right contrast and zero gain suppresses it. */
static bool material_check_polish(material_test_t *test, game_t *game);

/* Check the striped sky on the borrowed fixture. False on load, bake or sample failure. */
static bool material_check_large_probe(material_test_t *test, game_t *game);

/* True if both frames in the borrowed game match their linear-light means. */
static bool material_check_probe_means(const game_t *game, float exposure);

/* Load a linear probe into empty storage. File names are borrowed. False on load failure. */
static bool material_probe_init(skybox_t *probe, const char *front, const char *other);

/* Reject out-of-range and nonfinite probe strengths at the draw API. */
static bool material_check_reflection_strength(material_test_t *test, game_t *game);

/* Compare a display sample with linear radiance after exposure and sRGB encoding. */
static bool material_matches_linear(int actual, float linear, float exposure);

/* Exercise glTF import, upload and placement when one PNG has four material uses. */
static gpu_status_t material_check_import(material_test_t *test, game_t *game);

/* Isolate the two transfer functions by sampling each texture through emission. */
static bool material_check_encoding(material_test_t *test, game_t *game, scene_material_t material);

gpu_status_t gpu_check_material(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    /* Keep the temporary scene off the WebAssembly stack. */
    material_test_t *test = calloc(1, sizeof(*test));
    if (test == NULL)
        return GPU_ERR_ALLOC;
    gpu_status_t status = material_check_paths(test, game);
    gltf_gpu_destroy(test->upload);
    gltf_asset_destroy(test->triangle);
    for (size_t i = 0; i < MATERIAL_MAPS; i++)
        texture_deinit(&test->maps[i]);
    mesh_deinit(&test->reflected);
    mesh_deinit(&test->mirrored);
    mesh_deinit(&test->quad.mesh);
    free(test);
    if (!render_device_is_ok())
        return GPU_ERR_RENDER;
    printf("%s GGX material checks\n", status == GPU_OK ? "PASS" : "FAIL");
    return status;
}

static gpu_status_t material_check_paths(material_test_t *test, game_t *game)
{
    assert(test != NULL && game != NULL);
    if (!material_init(test, game))
        return GPU_ERR_SCENE;
    if (!material_check_upload())
        return GPU_ERR_ASSET;
    if (!material_load_maps(test))
        return GPU_ERR_ASSET;
    if (!material_check_variants(test, game) || !material_check_direct(test, game) ||
        !material_check_reference(test, game))
        return GPU_ERR_PICTURE;
    test->pass.force_rgba8 = true;
    if (!material_check_variants(test, game) || !material_check_direct(test, game) ||
        !material_check_reference(test, game))
        return GPU_ERR_PICTURE;
    test->pass.force_rgba8 = false;
    if (!material_check_directions(test, game))
        return GPU_ERR_PICTURE;
    /* A unit point one metre in front gives nearly the same centre irradiance.
     * Exercise both data maps in this shader variant too. */
    light_t point = {.position = {0, 0, -2}, .color = {1, 1, 1}, .intensity = 1, .range_m = 4};
    test->pass.env.sun_intensity = 0;
    test->pass.local_lights = (light_list_t){.lights = &point, .count = 1};
    bool matches = material_compare_variant(test, game, MATERIAL_REFERENCE, NULL) &&
                   material_check_direct(test, game);
    test->pass.local_lights = (light_list_t){0};
    if (!matches)
        return GPU_ERR_PICTURE;
    if (!material_check_environment(test, game) || !material_check_lit_environment(test, game))
        return GPU_ERR_PICTURE;
    if (!material_check_direct_occlusion(test, game) ||
        !material_check_reflection_strength(test, game))
        return GPU_ERR_PICTURE;
    if (!material_check_indirect(test, game))
        return GPU_ERR_PICTURE;
    return material_check_import(test, game);
}

static bool material_init(material_test_t *test, game_t *game)
{
    assert(test != NULL && game != NULL);
    const vec3_t shape = {2, 1, -MATERIAL_QUAD_DISTANCE};
    if (gpu_quad_init(&test->quad, game, shape) != GPU_OK)
        return false;
    if (gpu_quad_upload(&test->mirrored, shape, true, false) != GPU_OK)
        return false;
    /* Reverse winding before reflecting X so the test stays front-facing. */
    if (gpu_quad_upload(&test->reflected, shape, false, true) != GPU_OK)
        return false;
    /* Half exposure keeps the white Lambert reference below display clipping. */
    test->pass = (render_pass_t){
        .scene = &test->quad.scene, .camera = &test->quad.camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {0, 0, -1}, .sun_color = {1, 1, 1}, .sun_intensity = 1,
                .exposure = 0.5f, .tone = RENDER_TONE_NONE}
    };
    return true;
}

static bool material_load_maps(material_test_t *test)
{
    assert(test != NULL);
    static const uint8_t pixels[MATERIAL_GENERATED][GPU_RGBA] = {
        [MATERIAL_FLAT] = {128, 128, 255, 255},
        [MATERIAL_TILT_X] = {141, 128, 254, 255},
        [MATERIAL_TILT_Y] = {128, 141, 254, 255},
        [MATERIAL_SMOOTH] = {37, 51, 255, 255},
        [MATERIAL_DIELECTRIC] = {MATERIAL_OCCLUSION_RED, 255, 0, 255}
    };
    static const char *const files[] = {
        "assets/ToyCar/ToyCar_basecolor.png",
        "assets/ToyCar/ToyCar_occlusion_roughness_metallic.png",
        "assets/ToyCar/ToyCar_normal.png"
    };
    for (size_t i = 0; i < MATERIAL_GENERATED; i++) {
        texture_rgba8_t texel = {
            .pixels = pixels[i], .bytes = sizeof(pixels[i]), .width_px = 1, .height_px = 1
        };
        if (texture_upload_rgba(&test->maps[i], texel, TEXTURE_LINEAR) != TEXTURE_OK)
            return false;
    }
    for (size_t i = MATERIAL_BASE; i < MATERIAL_MAPS; i++) {
        char path[PATH_BYTES] = {0};
        texture_space_t space = i == MATERIAL_BASE ? TEXTURE_SRGB : TEXTURE_LINEAR;
        if (gpu_asset_path(path, sizeof(path), files[i - MATERIAL_BASE]) != GPU_OK)
            return false;
        if (texture_load_2d(&test->maps[i], path, space) != TEXTURE_OK)
            return false;
    }
    return true;
}

static bool material_check_upload(void)
{
    static const uint8_t pixel[GPU_RGBA] = {0};
    texture_t output = texture_empty();
    texture_rgba8_t image = {
        .pixels = pixel, .bytes = sizeof(pixel) - 1, .width_px = 1, .height_px = 1
    };
    texture_status_t status = texture_upload_rgba(&output, image, TEXTURE_LINEAR);
    bool rejected = status == TEXTURE_ERR_ARG && !texture_is_live(output);
    texture_deinit(&output);
    image.bytes = sizeof(pixel);
    image.width_px = 0;
    status = texture_upload_rgba(&output, image, TEXTURE_LINEAR);
    bool limited = status == TEXTURE_ERR_LIMIT && !texture_is_live(output);
    texture_deinit(&output);
    return rejected && limited;
}

static bool material_read(material_test_t *test, renderer_t *renderer, gpu_frame_t *frame,
                          scene_material_t material)
{
    assert(test != NULL && renderer != NULL && frame != NULL);
    if (scene_set_material(&test->quad.scene, test->quad.surface, material) != SCENE_OK)
        return false;
    if (render_draw(renderer, &test->pass) != RENDER_OK)
        return false;
    if (render_read_rgba(frame->pixels[0], GPU_WIDTH, GPU_HEIGHT) != RENDER_OK)
        return false;
    return render_device_is_ok();
}

static bool material_compare_variant(material_test_t *test, game_t *game,
                                     scene_material_t material, const render_variant_t *expected)
{
    assert(test && game && !test->pass.specialize_materials);
    renderer_t *renderer = &game->renderer;
    if (!material_read(test, renderer, &game->baseline, material))
        return false;
    uint32_t general = renderer->mesh_program;
    test->pass.specialize_materials = true;
    bool drawn = material_read(test, renderer, &game->candidate, material);
    test->pass.specialize_materials = false;
    if (!drawn || memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0)
        return false;
    if (!expected)
        return renderer->mesh_program == general && general != 0;
    const render_mesh_program_t *mesh = &expected->mesh;
    return mesh->shader.program && renderer->mesh_program == mesh->shader.program &&
           renderer->mesh_program != general && mesh->ggx < 0 && mesh->has_emissive < 0 &&
           mesh->has_normal < 0 && mesh->has_packed < 0;
}

static bool material_check_mixed(material_test_t *test, game_t *game)
{
    assert(test && game);
    scene_t *scene = &test->quad.scene;
    scene_material_t lambert = MATERIAL_REFERENCE;
    lambert.ggx = false;
    size_t other = NN_NONE;
    if (scene_add(scene, &other, NN_NONE) != SCENE_OK ||
        scene_set_drawable(scene, other, test->quad.mesh, game->white) != SCENE_OK ||
        scene_set_material(scene, other, lambert) != SCENE_OK ||
        scene_set_position(scene, other, vec_make(1, 0, 1)) != SCENE_OK)
        return false;
    scene_update(scene);
    if (!material_compare_variant(test, game, MATERIAL_REFERENCE, NULL) ||
        scene_set_visible(scene, other, false) != SCENE_OK)
        return false;
    scene_update(scene);
    if (!material_compare_variant(test, game, MATERIAL_REFERENCE, &game->renderer.scalar_ggx))
        return false;
    if (scene_remove(scene, other) != SCENE_OK)
        return false;
    scene_update(scene);
    return true;
}

static bool material_check_variants(material_test_t *test, game_t *game)
{
    assert(test && game);
    renderer_t *renderer = &game->renderer;
    scene_material_t material = MATERIAL_REFERENCE;
    if (!material_compare_variant(test, game, material, &renderer->scalar_ggx))
        return false;
    uint32_t program = renderer->mesh_program;
    material.ggx = false;
    if (!material_compare_variant(test, game, material, &renderer->lambert))
        return false;
    material.ggx = true;
    material.metallic_roughness = test->maps[MATERIAL_DIELECTRIC];
    if (!material_compare_variant(test, game, material, NULL))
        return false;
    material = MATERIAL_REFERENCE;
    material.normal_map = test->maps[MATERIAL_TILT_X];
    material.normal_scale = 1;
    if (!material_compare_variant(test, game, material, NULL))
        return false;
    material = MATERIAL_REFERENCE;
    material.emissive = vec_make(MATERIAL_HALF, 0, 0);
    material.emissive_strength = 1;
    material.emissive_map = test->maps[MATERIAL_BASE];
    if (!material_compare_variant(test, game, material, NULL))
        return false;
    material.emissive_map = texture_empty();
    material.roughness = MATERIAL_POLISHED;
    if (!material_compare_variant(test, game, material, &renderer->scalar_ggx))
        return false;
    return renderer->mesh_program == program && material_check_mixed(test, game);
}

static bool material_check_dielectric(material_test_t *test, game_t *game, int *out_rough)
{
    assert(test != NULL && game != NULL && out_rough != NULL);
    scene_material_t material = scene_material_default();
    gpu_frame_t *baseline = &game->baseline;
    gpu_frame_t *candidate = &game->candidate;
    renderer_t *renderer = &game->renderer;
    material.ggx = false;
    if (!material_read(test, renderer, baseline, material))
        return false;
    material.ggx = true;
    if (!material_read(test, renderer, candidate, material))
        return false;
    int lambert = baseline->pixels[MATERIAL_CENTER][0];
    int rough = candidate->pixels[MATERIAL_CENTER][0];
    printf("%s Lambert %d, rough dielectric %d\n",
           renderer->scene_target.floating ? "RGBA16F" : "RGBA8", lambert, rough);
    if (lambert < MATERIAL_LAMBERT_MIN || lambert > MATERIAL_LAMBERT_MAX ||
        abs(rough - lambert) > MATERIAL_LAMBERT_TOLERANCE)
        return false;
    *out_rough = rough;
    return material_is_bounded(candidate, baseline);
}

static bool material_is_bounded(const gpu_frame_t *sample, const gpu_frame_t *reference)
{
    assert(sample && reference);
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        const uint8_t *pixel = sample->pixels[i];
        const uint8_t *limit = reference->pixels[i];
        if (pixel[0] > limit[0] || pixel[1] > limit[1] || pixel[2] > limit[2])
            return false;
    }
    return true;
}

static bool material_check_layers(material_test_t *test, game_t *game)
{
    assert(test && game);
    scene_material_t material = scene_material_default();
    renderer_t *renderer = &game->renderer;
    material.metallic = 1;
    material.tint = vec_zero();
    material.clearcoat = 1;
    material.clearcoat_roughness = 1;
    if (!material_read(test, renderer, &game->baseline, material))
        return false;
    material.clearcoat_roughness = MATERIAL_HALF;
    if (!material_read(test, renderer, &game->candidate, material))
        return false;
    int rough = game->baseline.pixels[MATERIAL_CENTER][0];
    int smooth = game->candidate.pixels[MATERIAL_CENTER][0];
    if (rough <= 0 || smooth <= rough)
        return false;
    material = scene_material_default();
    material.transmission = 1;
    if (!material_read(test, renderer, &game->candidate, material))
        return false;
    int glass = game->candidate.pixels[MATERIAL_CENTER][0];
    /* Both reflect the same rough dielectric lobe with no diffuse. */
    printf("Clearcoat rough %d, polished %d, clear glass %d\n", rough, smooth, glass);
    return abs(glass - rough) <= MATERIAL_REFERENCE_TOLERANCE;
}

static bool material_check_coat_probe(material_test_t *test, game_t *game)
{
    assert(test && game && test->pass.reflection_probe);
    scene_material_t material = scene_material_default();
    material.metallic = 1;
    material.tint = vec_zero();
    material.clearcoat = 1;
    material.clearcoat_roughness = MATERIAL_POLISHED;
    if (!material_read(test, &game->renderer, &game->candidate, material))
        return false;
    /* The base reflects nothing. Near normal incidence the coat returns 4% of +Z. */
    float exposure = test->pass.env.exposure;
    int left = game->candidate.pixels[MATERIAL_PROBE_LEFT][0];
    int right = game->candidate.pixels[MATERIAL_PROBE_RIGHT][0];
    bool valid = material_matches_linear(left, 0, exposure) &&
                 material_matches_linear(right, MATERIAL_F0, exposure);
    printf("%s clearcoat probe left red %d, right red %d\n", valid ? "PASS" : "FAIL", left, right);
    return valid;
}

static bool material_check_glass(material_test_t *test, game_t *game)
{
    assert(test && game && test->pass.reflection_probe);
    scene_material_t material = scene_material_default();
    material.roughness = MATERIAL_POLISHED;
    material.transmission = 1;
    if (!material_read(test, &game->renderer, &game->candidate, material))
        return false;
    /* Red reflection changes across +Z. Both transmitted rays sample half red on -Z. */
    float transmitted = MATERIAL_HALF * (1 - MATERIAL_F0);
    float exposure = test->pass.env.exposure;
    int left = game->candidate.pixels[MATERIAL_PROBE_LEFT][0];
    int right = game->candidate.pixels[MATERIAL_PROBE_RIGHT][0];
    printf("Glass probe left red %d, right red %d\n", left, right);
    if (!material_matches_linear(left, transmitted, exposure) ||
        !material_matches_linear(right, transmitted + MATERIAL_F0, exposure))
        return false;
    material.metallic = 1;
    if (!material_read(test, &game->renderer, &game->baseline, material))
        return false;
    material.transmission = 0;
    return material_read(test, &game->renderer, &game->candidate, material) &&
           !memcmp(&game->candidate, &game->baseline, sizeof(game->baseline));
}

static bool material_check_direct(material_test_t *test, game_t *game)
{
    assert(test != NULL && game != NULL);
    scene_material_t material = scene_material_default();
    gpu_frame_t *baseline = &game->baseline;
    gpu_frame_t *candidate = &game->candidate;
    renderer_t *renderer = &game->renderer;
    int rough = 0;
    if (!material_check_layers(test, game) || !material_check_dielectric(test, game, &rough))
        return false;
    material.metallic = 1;
    if (!material_read(test, renderer, baseline, material))
        return false;
    material.roughness = MATERIAL_POLISHED;
    if (!material_read(test, renderer, candidate, material))
        return false;
    int bright = candidate->pixels[MATERIAL_CENTER][0];
    int dark = candidate->pixels[MATERIAL_AWAY][0];
    printf("Metal rough -> smooth, mirror %d -> %d, away %d -> %d\n",
           baseline->pixels[MATERIAL_CENTER][0], bright, baseline->pixels[MATERIAL_AWAY][0], dark);
    if (bright <= baseline->pixels[MATERIAL_CENTER][0] ||
        dark >= baseline->pixels[MATERIAL_AWAY][0])
        return false;
    material.normal_map = test->maps[MATERIAL_FLAT];
    if (!material_read(test, renderer, baseline, material))
        return false;
    if (memcmp(baseline, candidate, sizeof(*baseline)) != 0)
        return false;
    material.normal_map = test->maps[MATERIAL_TILT_X];
    material.normal_scale = 0;
    if (!material_read(test, renderer, baseline, material))
        return false;
    if (memcmp(baseline, candidate, sizeof(*baseline)) != 0)
        return false;
    puts("PASS flat normal and zero scale byte-identical");
    return material_check_packed(test, game, rough);
}

static bool material_check_directions(material_test_t *test, game_t *game)
{
    assert(test && game);
    if (!material_check_axes(test, game, test->quad.mesh, 1))
        return false;
    if (!material_check_axes(test, game, test->mirrored, 1))
        return false;
    if (!material_check_axes(test, game, test->reflected, -1))
        return false;
    gpu_quad_t *quad = &test->quad;
    if (scene_set_scale(&quad->scene, quad->surface, vec_make(1, 1, 1)) != SCENE_OK)
        return false;
    if (scene_set_drawable(&quad->scene, quad->surface, quad->mesh, game->white) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    return true;
}

static bool material_check_axes(material_test_t *test, game_t *game, mesh_t mesh, float scale_x)
{
    assert(test && game);
    gpu_quad_t *quad = &test->quad;
    if (scene_set_scale(&quad->scene, quad->surface, vec_make(scale_x, 1, 1)) != SCENE_OK)
        return false;
    if (scene_set_drawable(&quad->scene, quad->surface, mesh, game->white) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    scene_material_t material = scene_material_default();
    material.roughness = MATERIAL_POLISHED;
    material.metallic = 1;
    gpu_frame_t *frame = &game->candidate;
    /* A +X tilt reflects toward a viewer on the left of the quad's centre.
     * Mirroring U or reflecting the model across X moves that peak to the right. */
    material.normal_map = test->maps[MATERIAL_TILT_X];
    if (!material_read(test, &game->renderer, frame, material))
        return false;
    int left = frame->pixels[MATERIAL_CENTER - MATERIAL_TILT_PX][0];
    int right = frame->pixels[MATERIAL_CENTER + MATERIAL_TILT_PX][0];
    bool flipped = mesh.vao == test->mirrored.vao || scale_x < 0;
    material.normal_map = test->maps[MATERIAL_TILT_Y];
    if (!material_read(test, &game->renderer, frame, material))
        return false;
    int below = frame->pixels[MATERIAL_CENTER - MATERIAL_TILT_PX * GPU_WIDTH][0];
    int above = frame->pixels[MATERIAL_CENTER + MATERIAL_TILT_PX * GPU_WIDTH][0];
    printf("Tilt X left/right %d/%d, Y below/above %d/%d, mirror U %d, scale X %.0f\n",
           left, right, below, above, mesh.vao == test->mirrored.vao, scale_x);
    return below > above && (flipped ? right > left : left > right);
}

static int material_reference_code(float fov_y_rad, float exposure)
{
    /* For a +Z plane, pixel centres determine the view ray. The projected GGX
     * distribution below includes pi to match the engine's Lambert light units. */
    float focal = (float)GPU_HEIGHT * MATERIAL_HALF / tanf(fov_y_rad * MATERIAL_HALF);
    vec3_t view = vec_normalize(vec_make(-MATERIAL_OFFSET - MATERIAL_HALF, -MATERIAL_HALF, focal));
    vec3_t light = vec_normalize(vec_scale(MATERIAL_GRAZING, -1));
    vec3_t halfway = vec_normalize(vec_add(view, light));
    float alpha = MATERIAL_REFERENCE.roughness * MATERIAL_REFERENCE.roughness;
    float alpha_sq = alpha * alpha;
    float denominator = 1 + (alpha_sq - 1) * halfway.z * halfway.z;
    float distribution = alpha_sq / (denominator * denominator);
    float masking = sqrtf(1 + alpha_sq * (1 / (view.z * view.z) - 1));
    float shadowing = sqrtf(1 + alpha_sq * (1 / (light.z * light.z) - 1));
    float visibility = MATERIAL_HALF / (view.z * light.z * (masking + shadowing));
    float base = MATERIAL_REFERENCE.tint.x;
    float metal = MATERIAL_REFERENCE.metallic;
    float f0 = MATERIAL_F0 + metal * (base - MATERIAL_F0);
    float grazing = 1 - vec_dot(halfway, view);
    float square = grazing * grazing;
    float fresnel = f0 + (1 - f0) * square * square * grazing;
    float diffuse = (1 - metal) * (1 - fresnel) * base;
    float direct = (diffuse + distribution * visibility * fresnel) * light.z;
    float encoded = color_linear_to_srgb(direct * MATERIAL_REFERENCE_LIGHT * exposure);
    return (int)lroundf(MATERIAL_BYTE * encoded);
}

static bool material_check_reference(material_test_t *test, game_t *game)
{
    assert(test && game);
    render_env_t original = test->pass.env;
    test->pass.env.light_dir = MATERIAL_GRAZING;
    test->pass.env.sun_intensity = MATERIAL_REFERENCE_LIGHT;
    bool drawn = material_read(test, &game->renderer, &game->candidate, MATERIAL_REFERENCE);
    test->pass.env = original;
    if (!drawn)
        return false;
    float lens = test->quad.camera.cfg.lens.fov_y_rad;
    int expected = material_reference_code(lens, original.exposure);
    int actual = game->candidate.pixels[MATERIAL_AWAY][0];
    printf("Unclipped GGX red, CPU %d GPU %d\n", expected, actual);
    return actual > 0 && actual < UINT8_MAX &&
           abs(expected - actual) <= MATERIAL_REFERENCE_TOLERANCE;
}

static bool material_check_packed(material_test_t *test, game_t *game, int rough)
{
    assert(test != NULL && game != NULL);
    scene_material_t material = scene_material_default();
    gpu_frame_t *baseline = &game->baseline;
    renderer_t *renderer = &game->renderer;
    int bright = game->candidate.pixels[MATERIAL_CENTER][0];
    int dark = game->candidate.pixels[MATERIAL_AWAY][0];
    material.metallic = 1;
    material.metallic_roughness = test->maps[MATERIAL_SMOOTH];
    if (!material_read(test, renderer, baseline, material))
        return false;
    if (abs(baseline->pixels[MATERIAL_CENTER][0] - bright) > 1 ||
        abs(baseline->pixels[MATERIAL_AWAY][0] - dark) > 1)
        return false;
    material.metallic_roughness = test->maps[MATERIAL_DIELECTRIC];
    if (!material_read(test, renderer, baseline, material))
        return false;
    if (abs(baseline->pixels[MATERIAL_CENTER][0] - rough) > 1)
        return false;
    puts("PASS packed G roughness and B metallic agree with scalar factors");
    return true;
}

static bool material_check_indirect(material_test_t *test, game_t *game)
{
    assert(test != NULL && game != NULL);
    scene_material_t material = scene_material_default();
    material.metallic = 1;
    material.emissive = vec_make(1, 0, 0);
    material.emissive_strength = 1;
    render_env_t *env = &test->pass.env;
    env->sun_intensity = 0;
    env->ambient = 1;
    env->sky_ambient = vec_make(0, 0, 0.5f);
    gpu_frame_t *baseline = &game->baseline;
    renderer_t *renderer = &game->renderer;
    if (!material_read(test, renderer, baseline, material))
        return false;
    const uint8_t *center = baseline->pixels[MATERIAL_CENTER];
    printf("Emission plus sky RGB %d %d %d\n", center[0], center[1], center[2]);
    if (abs(center[0] - MATERIAL_HALF_LINEAR) > 1 || center[1] != 0 ||
        abs(center[2] - MATERIAL_QUARTER_LINEAR) > 1)
        return false;
    return material_check_authored(test, game);
}

static bool material_check_environment(material_test_t *test, game_t *game)
{
    assert(test && game);
    render_env_t saved = test->pass.env;
    bool valid = material_check_occlusion(test, game) && material_check_reflection(test, game) &&
                 material_check_large_probe(test, game);
    test->pass.env = saved;
    return valid;
}

static bool material_check_lit_environment(material_test_t *test, game_t *game)
{
    assert(test && game && test->pass.local_lights.count == 0);
    /* Keep the lamp outside the receiver's range so it only selects the local-light program. */
    const light_t point = {
        .position = {0, 0, 100}, .color = {1, 1, 1}, .intensity = 1, .range_m = 1
    };
    test->pass.local_lights = (light_list_t){.lights = &point, .count = 1};
    bool valid = material_check_environment(test, game);
    test->pass.local_lights = (light_list_t){0};
    return valid;
}

static bool material_check_occlusion(material_test_t *test, game_t *game)
{
    assert(test && game);
    scene_material_t material = scene_material_default();
    material.metallic_roughness = test->maps[MATERIAL_DIELECTRIC];
    material.tint.y = 0;
    material.tint.z = 0;
    material.emissive = vec_make(0, 0, 1);
    material.emissive_strength = 1;
    render_env_t *env = &test->pass.env;
    /* Red is diffuse, green is dielectric specular (0.04 * 6.25), blue is emission. */
    const float sky_green = 6.25f;
    const float occlusion = (float)MATERIAL_OCCLUSION_RED / MATERIAL_BYTE;
    env->sun_intensity = 0;
    env->ambient = 1;
    env->sky_ambient = vec_make(0, sky_green, 0);
    if (!material_read(test, &game->renderer, &game->baseline, material))
        return false;
    material.occlusion_strength = 1;
    if (!material_read(test, &game->renderer, &game->candidate, material))
        return false;
    const uint8_t *before = game->baseline.pixels[MATERIAL_CENTER];
    const uint8_t *after = game->candidate.pixels[MATERIAL_CENTER];
    bool valid = material_matches_linear(before[0], 1, env->exposure) &&
                 material_matches_linear(after[0], occlusion, env->exposure) &&
                 material_matches_linear(before[1], MATERIAL_F0 * sky_green, env->exposure) &&
                 material_matches_linear(after[1], MATERIAL_F0 * sky_green * occlusion,
                                         env->exposure) &&
                 material_matches_linear(before[2], 1, env->exposure) &&
                 material_matches_linear(after[2], 1, env->exposure);
    printf("%s packed AO diffuse red %u -> %u, specular green %u -> %u, "
           "emission blue %u -> %u\n", valid ? "PASS" : "FAIL",
           before[0], after[0], before[1], after[1], before[2], after[2]);
    return valid;
}

static bool material_check_direct_occlusion(material_test_t *test, game_t *game)
{
    assert(test && game && test->pass.local_lights.count == 0);
    render_env_t saved = test->pass.env;
    render_env_t *env = &test->pass.env;
    env->sun_color = vec_make(1, 0, 0);
    env->sun_intensity = MATERIAL_HALF;
    env->ambient = 0;
    env->sky_ambient = vec_zero();
    const light_t point = {
        .position = {0, 0, -2}, .color = {0, 1, 0}, .intensity = MATERIAL_HALF, .range_m = 4
    };
    test->pass.local_lights = (light_list_t){.lights = &point, .count = 1};
    scene_material_t material = scene_material_default();
    material.metallic_roughness = test->maps[MATERIAL_DIELECTRIC];
    bool baseline = material_read(test, &game->renderer, &game->baseline, material);
    material.occlusion_strength = 1;
    bool candidate = baseline && material_read(test, &game->renderer, &game->candidate, material);
    test->pass.local_lights = (light_list_t){0};
    *env = saved;
    if (!candidate)
        return false;
    const uint8_t *before = game->baseline.pixels[MATERIAL_CENTER];
    const uint8_t *after = game->candidate.pixels[MATERIAL_CENTER];
    bool valid = before[0] == after[0] && before[0] > MATERIAL_REFERENCE_TOLERANCE &&
                 before[1] == after[1] && before[1] > MATERIAL_REFERENCE_TOLERANCE;
    printf("%s packed AO preserves direct sun red %u -> %u and point green %u -> %u\n",
           valid ? "PASS" : "FAIL", before[0], after[0], before[1], after[1]);
    return valid;
}

static bool material_check_reflection(material_test_t *test, game_t *game)
{
    assert(test && game);
    skybox_t probe = skybox_empty();
    if (skybox_prepare_lighting(&probe) != SKYBOX_ERR_ARG ||
        !material_probe_init(&probe, "assets/probe-split.ppm", "assets/probe-half-red.ppm"))
        return false;
    bool valid = material_sample_probe(test, game, &probe) &&
                 material_check_probe_edge(test, game, &probe) &&
                 material_check_coat_probe(test, game) && material_check_glass(test, game) &&
                 material_check_lighting(test, game, &probe);
    test->pass.reflection_probe = NULL;
    uint32_t radiance = probe.radiance.id;
    uint32_t response = probe.response.id;
    skybox_deinit(&probe);
    return valid && render_device_count_objects(radiance, 0, 0) == 0 &&
           render_device_count_objects(response, 0, 0) == 0;
}

static bool material_sample_probe(material_test_t *test, game_t *game, const skybox_t *probe)
{
    assert(test && game && probe);
    static const material_probe_sample_t samples[] = {
        {"missing", false, 0, 1, 1, 0, 0.5f, 0},
        {"off-axis", true, 0, 1, 1, 1, 0, 0},
        /* At cube u near 0.7, LOD 1.5 blends 1 at 4px and 0.9 at 2px. */
        {"half rough", true, 0.5f, 1, 1, 0.95f, 0, 0.05f},
        {"rough", true, 1, 1, 1, 0.5f, 0, 0.5f},
        {"blend", true, 0, 0.5f, 1, 0.5f, 0.25f, 0},
        {"dim", true, 0, 1, 0.5f, 0.5f, 0, 0}
    };
    scene_material_t metal = scene_material_default();
    metal.metallic = 1;
    render_env_t *env = &test->pass.env;
    env->sun_intensity = 0;
    env->ambient = 0;
    env->sky_ambient = vec_make(0, 0, MATERIAL_HALF);
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        test->pass.reflection_probe = samples[i].enabled ? probe : NULL;
        metal.roughness = samples[i].roughness;
        env->reflection_strength = samples[i].strength;
        env->sky_intensity = samples[i].intensity;
        if (!material_read(test, &game->renderer, &game->candidate, metal))
            return false;
        const uint8_t *right = game->candidate.pixels[MATERIAL_PROBE_RIGHT];
        const uint8_t *left = game->candidate.pixels[MATERIAL_PROBE_LEFT];
        bool valid = material_matches_linear(right[0], samples[i].red, env->exposure) &&
                     material_matches_linear(right[2], samples[i].blue, env->exposure) &&
                     material_matches_linear(left[0], samples[i].left_red, env->exposure);
        printf("%s cubemap %s, right red %u blue %u, left red %u\n",
               valid ? "PASS" : "FAIL", samples[i].name, right[0], right[2], left[0]);
        if (!valid)
            return false;
    }
    return true;
}

static bool material_check_probe_edge(material_test_t *test, game_t *game, const skybox_t *probe)
{
    scene_t *scene = &test->quad.scene;
    size_t eye = NN_NONE;
    mat4_t edge_view;
    const vec3_t position = {-MATERIAL_QUAD_DISTANCE, 0, 0};
    const vec3_t target = {0, 0, -MATERIAL_QUAD_DISTANCE};
    if (scene_resolve_ref(scene, &eye, test->quad.camera.node) != SCENE_OK ||
        mat_camera_world(&edge_view, position, target, vec_make(0, 1, 0)) != MAT_OK ||
        scene_set_local(scene, eye, edge_view) != SCENE_OK)
        return false;
    scene_update(scene);
    /* The center ray reflects along +X/+Z. At LOD 2 the red half of +Z
     * meets the half-red +X face, so both central pixels should blend to 0.75. */
    scene_material_t metal = scene_material_default();
    metal.metallic = 1;
    metal.roughness = 2.0f / 3.0f;
    test->pass.reflection_probe = probe;
    test->pass.env.reflection_strength = 1;
    test->pass.env.sky_intensity = 1;
    bool rendered = material_read(test, &game->renderer, &game->candidate, metal);
    scene_status_t restored = scene_set_pose(scene, eye, SCENE_POSE_TRS);
    scene_update(scene);
    if (!rendered || restored != SCENE_OK)
        return false;
    int left = game->candidate.pixels[MATERIAL_CENTER - 1][0];
    int right = game->candidate.pixels[MATERIAL_CENTER][0];
    float exposure = test->pass.env.exposure;
    bool valid = material_matches_linear(left, 0.75f, exposure) &&
                 material_matches_linear(right, 0.75f, exposure);
    printf("%s seamless cubemap edge, left red %d, right red %d\n",
           valid ? "PASS" : "FAIL", left, right);
    return valid;
}

static bool material_check_lighting(material_test_t *test, game_t *game, skybox_t *probe)
{
    assert(test && game && probe);
    if (skybox_prepare_lighting(probe) != SKYBOX_OK)
        return false;
    uint32_t radiance = probe->radiance.id;
    uint32_t response = probe->response.id;
    if (skybox_prepare_lighting(probe) != SKYBOX_OK ||
        probe->radiance.id != radiance || probe->response.id != response)
        return false;
    render_env_t *env = &test->pass.env;
    env->sky_ambient = vec_make(0, 0, 0);
    env->sky_intensity = 1;
    env->reflection_strength = 1;
    test->pass.reflection_probe = probe;
    scene_material_t surface = scene_material_default();
    surface.roughness = 1;
    if (!material_read(test, &game->renderer, &game->baseline, surface))
        return false;
    surface.metallic = 1;
    if (!material_read(test, &game->renderer, &game->candidate, surface))
        return false;
    int diffuse = game->baseline.pixels[MATERIAL_CENTER][0];
    int metal = game->candidate.pixels[MATERIAL_CENTER][0];
    /* At V = N, the split cube averages 1/2 red. With roughness and F0 both
     * one the Smith integral over cosine x is integral(x / (1 + x)) = 1 - ln 2. */
    float expected = MATERIAL_HALF * (1 - logf(2));
    bool valid = material_matches_linear(diffuse, MATERIAL_HALF, env->exposure) &&
                 material_matches_linear(metal, expected, env->exposure);
    printf("%s filtered sky, diffuse red %d, rough metal red %d\n",
           valid ? "PASS" : "FAIL", diffuse, metal);
    return valid && material_check_polish(test, game);
}

static bool material_check_polish(material_test_t *test, game_t *game)
{
    assert(test && game);
    scene_material_t surface = scene_material_default();
    surface.metallic = 1;
    surface.roughness = MATERIAL_POLISHED;
    if (!material_read(test, &game->renderer, &game->baseline, surface))
        return false;
    test->pass.env.reflection_strength = 0;
    if (!material_read(test, &game->renderer, &game->candidate, surface))
        return false;
    int left = game->baseline.pixels[MATERIAL_PROBE_LEFT][0];
    int right = game->baseline.pixels[MATERIAL_PROBE_RIGHT][0];
    int off = game->candidate.pixels[MATERIAL_PROBE_RIGHT][0];
    bool valid = left < MATERIAL_QUARTER_LINEAR && right > MATERIAL_QUARTER_LINEAR &&
                 off <= MATERIAL_REFERENCE_TOLERANCE;
    printf("%s polished sky, left red %d, right red %d, disabled %d\n",
           valid ? "PASS" : "FAIL", left, right, off);
    return valid;
}

static bool material_check_large_probe(material_test_t *test, game_t *game)
{
    assert(test && game && !test->pass.reflection_probe);
    skybox_t probe = skybox_empty();
    if (!material_probe_init(&probe, "assets/probe-stripes-green.png", "assets/probe-stripes.png"))
        return false;
    test->pass.reflection_probe = &probe;
    test->pass.env.sun_intensity = 0;
    test->pass.env.reflection_strength = 1;
    test->pass.env.sky_intensity = 1;
    scene_material_t surface = scene_material_default();
    surface.roughness = 1;
    bool diffuse = skybox_prepare_lighting(&probe) == SKYBOX_OK &&
                   material_read(test, &game->renderer, &game->baseline, surface);
    surface.roughness = 0;
    surface.metallic = 1;
    bool polished = diffuse && material_read(test, &game->renderer, &game->candidate, surface);
    test->pass.reflection_probe = NULL;
    skybox_deinit(&probe);
    return polished && material_check_probe_means(game, test->pass.env.exposure);
}

static bool material_check_probe_means(const game_t *game, float exposure)
{
    assert(game && exposure > 0);
    /* Each 4x4 footprint has two bright red columns. A single bilinear tap sees only red. */
    int red = game->candidate.pixels[MATERIAL_CENTER][0];
    int green = game->baseline.pixels[MATERIAL_CENTER][1];
    float irradiance = color_srgb_to_linear((float)green / MATERIAL_BYTE) / exposure;
    /* The +Z face covers one third of the hemisphere before cosine weighting. */
    bool valid = material_matches_linear(red, MATERIAL_HALF, exposure) &&
                 fabsf(irradiance - MATERIAL_FACE_IRRADIANCE) <= MATERIAL_FACE_TOLERANCE;
    printf("%s filtered 512 px sky, polished red %d, diffuse green %.3f\n",
           valid ? "PASS" : "FAIL", red, (double)irradiance);
    return valid;
}

static bool material_probe_init(skybox_t *probe, const char *front, const char *other)
{
    assert(probe && front && other);
    char front_path[PATH_BYTES] = {0};
    char other_path[PATH_BYTES] = {0};
    if (gpu_asset_path(front_path, sizeof(front_path), front) != GPU_OK ||
        gpu_asset_path(other_path, sizeof(other_path), other) != GPU_OK)
        return false;
    const char *paths[TEXTURE_CUBE_FACES] = {0};
    for (size_t i = 0; i < TEXTURE_CUBE_FACES; i++)
        paths[i] = i == MATERIAL_PROBE_POSITIVE_Z ? front_path : other_path;
    return texture_load_cube(&probe->texture, paths, TEXTURE_LINEAR) == TEXTURE_OK;
}

static bool material_check_reflection_strength(material_test_t *test, game_t *game)
{
    assert(test && game);
    static const float invalid[] = {-1, 2, NAN};
    render_pass_t pass = test->pass;
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        pass.env.reflection_strength = invalid[i];
        render_status_t status = render_draw(&game->renderer, &pass);
        printf("%s reject reflection strength %g\n",
               status == RENDER_ERR_ARG ? "PASS" : "FAIL", (double)invalid[i]);
        if (status != RENDER_ERR_ARG)
            return false;
    }
    return true;
}

static bool material_matches_linear(int actual, float linear, float exposure)
{
    int expected = (int)lroundf(MATERIAL_BYTE * color_linear_to_srgb(linear * exposure));
    return abs(actual - expected) <= MATERIAL_REFERENCE_TOLERANCE;
}

static bool material_check_authored(material_test_t *test, game_t *game)
{
    assert(test != NULL && game != NULL);
    scene_material_t material = scene_material_default();
    material.metallic = 1;
    render_env_t *env = &test->pass.env;
    gpu_frame_t *baseline = &game->baseline;
    gpu_frame_t *candidate = &game->candidate;
    renderer_t *renderer = &game->renderer;
    env->sun_intensity = 1;
    env->ambient = 0.1f;
    env->sky_ambient = vec_make(0.2f, 0.25f, 0.3f);
    gpu_quad_t *quad = &test->quad;
    texture_t base = test->maps[MATERIAL_BASE];
    if (scene_set_drawable(&quad->scene, quad->surface, quad->mesh, base) != SCENE_OK)
        return false;
    if (!material_read(test, renderer, baseline, material))
        return false;
    material.normal_map = test->maps[MATERIAL_NORMAL];
    material.metallic_roughness = test->maps[MATERIAL_PACKED];
    if (!material_read(test, renderer, candidate, material))
        return false;
    size_t changed = 0;
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        if (memcmp(baseline->pixels[i], candidate->pixels[i], GPU_RGBA) != 0)
            changed++;
    }
    printf("Toy Car data maps changed %zu pixels\n", changed);
    return changed > MATERIAL_MIN_AUTHORED_PIXELS;
}

static gpu_status_t material_check_import(material_test_t *test, game_t *game)
{
    assert(test && game);
    char path[PATH_BYTES] = {0};
    if (gpu_asset_path(path, sizeof(path), "assets/triangle.gltf") != GPU_OK)
        return GPU_ERR_ASSET;
    if (gltf_asset_create(&test->triangle, path) != GLTF_OK)
        return GPU_ERR_ASSET;
    if (gltf_gpu_create(&test->upload, test->triangle) != GLTF_OK)
        return GPU_ERR_ASSET;
    gltf_placement_t placement = {.parent = NN_NONE, .gpu = test->upload};
    size_t needed = 0;
    scene_t *scene = &test->quad.scene;
    if (gltf_scene_add(scene, &needed, test->triangle, placement) != GLTF_OK)
        return GPU_ERR_SCENE;
    if (needed != MATERIAL_TRIANGLE_SLOTS)
        return GPU_ERR_SCENE;
    size_t slot = scene->count - 1;
    const scene_node_t *node = &scene->nodes[slot];
    scene_material_t material = node->material;
    if (!material.ggx || !texture_is_live(material.normal_map) ||
        !texture_is_live(material.emissive_map) ||
        material.normal_map.id != material.metallic_roughness.id ||
        material.emissive_map.id != node->texture.id ||
        material.normal_map.id == material.emissive_map.id)
        return GPU_ERR_SCENE;
    if (scene_set_visible(scene, slot, false) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    if (!material_check_encoding(test, game, material))
        return GPU_ERR_PICTURE;
    /* A red point exercises the local program without adding to the sampled green. */
    static const light_t red = {
        .position = {0, 0, -2}, .color = {1, 0, 0}, .intensity = 1, .range_m = 4
    };
    test->pass.local_lights = (light_list_t){.lights = &red, .count = 1};
    bool matches = material_check_encoding(test, game, material);
    test->pass.local_lights = (light_list_t){0};
    return matches ? GPU_OK : GPU_ERR_PICTURE;
}

static bool material_check_encoding(material_test_t *test, game_t *game, scene_material_t material)
{
    assert(test && game);
    render_env_t *env = &test->pass.env;
    env->sun_intensity = 0;
    env->ambient = 0;
    env->sky_ambient = vec_make(0, 0, 0);
    material.emissive = vec_make(1, 1, 1);
    if (!material_read(test, &game->renderer, &game->baseline, material))
        return false;
    material.emissive_map = material.normal_map;
    if (!material_read(test, &game->renderer, &game->candidate, material))
        return false;
    int color = game->baseline.pixels[MATERIAL_CENTER][1];
    int data = game->candidate.pixels[MATERIAL_CENTER][1];
    printf("Shared glTF PNG, green through sRGB %d, linear %d\n", color, data);
    return color > 0 && data > color;
}
