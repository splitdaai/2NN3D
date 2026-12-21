/* test_appearance.c: validate a view and the lifetime of a local material override. */

#include <math.h>

#include "nn3d/appearance.h"
#include "test.h"

/* Accept neutral and boundary settings and reject malformed groups independently. */
static void test_appearance_ranges(void);

/* Preserve the response through presentation and clear it on slot reuse. */
static void test_appearance_lifetime(void);

void test_appearance_run(void)
{
    test_appearance_ranges();
    test_appearance_lifetime();
}

static void test_appearance_ranges(void)
{
    appearance_t view = appearance_default();
    test_check(!appearance_is_valid(NULL) && appearance_is_valid(&view) &&
               !view.lighting.light_props && view.water.ripple == 0 &&
               test_near(view.surface.dielectric_f0, 0.04f), "appearance neutral defaults");
    view.surface = (surface_response_t){.albedo = 2, .roughness = 0, .dielectric_f0 = 1};
    view.lighting = (appearance_lighting_t){.sky = 1, .light_props = true};
    view.water = (appearance_water_t){.tint = {1, 0, 1}, .ripple = 1};
    view.image = (appearance_image_t){.contrast = 2};
    test_check(appearance_is_valid(&view), "appearance range endpoints");
    appearance_t bad = view;
    bad.surface.roughness = INFINITY;
    test_check(!appearance_is_valid(&bad), "appearance infinite gain");
    bad = view;
    bad.lighting.local = NAN;
    test_check(!appearance_is_valid(&bad), "appearance nonfinite local weighting");
    bad = view;
    bad.water.tint.y = -1;
    test_check(!appearance_is_valid(&bad), "appearance negative water channel");
    bad = view;
    bad.water.ripple = 2;
    test_check(!appearance_is_valid(&bad), "appearance excessive slope");
    bad = view;
    bad.image.saturation = 3;
    test_check(!appearance_is_valid(&bad), "appearance excessive saturation");
}

static void test_appearance_lifetime(void)
{
    static scene_t scene;
    static scene_t shown;
    size_t node = NN_NONE;
    if (!test_check(scene_init(&scene) == SCENE_OK &&
                    scene_add(&scene, &node, NN_NONE) == SCENE_OK, "appearance add node"))
        return;
    scene_material_t wet = scene_material_default();
    wet.water = true;
    wet.override_surface = true;
    wet.surface = appearance_default().surface;
    wet.surface.albedo = 0.5f;
    if (!test_check(scene_set_material(&scene, node, wet) == SCENE_OK,
                    "appearance apply wet material"))
        return;
    scene_material_t invalid = wet;
    invalid.water = false;
    invalid.surface.dielectric_f0 = 2;
    test_check(scene_set_material(&scene, node, invalid) == SCENE_ERR_ARG,
               "appearance invalid override rejected");
    if (!test_check(scene_interpolate(&scene, &shown, 0.5f) == SCENE_OK,
                    "appearance present node"))
        return;
    scene_material_t presented = shown.nodes[node].material;
    test_check(presented.water && presented.override_surface &&
               test_near(presented.surface.albedo, wet.surface.albedo) &&
               test_near(presented.surface.dielectric_f0, wet.surface.dielectric_f0),
               "appearance rejected update leaves presentation intact");
    size_t replacement = NN_NONE;
    test_check(scene_remove(&scene, node) == SCENE_OK &&
               scene_add(&scene, &replacement, NN_NONE) == SCENE_OK && node == replacement &&
               !scene.nodes[node].material.water && !scene.nodes[node].material.override_surface,
               "appearance reused slot inherits the view again");
}
