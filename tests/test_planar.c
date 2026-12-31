/* test_planar.c: geometric invariants and the capture boundary without a device. */

#include <math.h>

#include "nn3d/planar.h"
#include "../src/gfx/render_planar.h"
#include "test.h"

/* Check the cumulative rotation and eye motion limits of an 800 by 600 view. */
static void test_planar_motion(planar_view_t saved);

/* Change the optical layers of a borrowed, visible mirror subject. */
static void test_planar_finish(const renderer_t *renderer, const render_pass_t *pass,
                               scene_material_t *material);

/* Change one input at a time without moving the eye. */
static void test_planar_invalidations(planar_view_t saved);

/* Collect both views, then skip the mirror while its render target remains allocated. */
static void test_planar_requests(void);

/* Merge levels before fallback and ignore history from a removed node. */
static void test_planar_views(renderer_t *renderer, scene_t *scene, nn_ref_t root);

/* Verify view dependencies using the renderer's real CPU content key. */
static void test_planar_content(void);

/* Resource contents can change even if both the pose and GL names stay fixed. */
static void test_planar_shadow(const renderer_t *renderer, render_pass_t pass);

/* Only visible grain depends on the absolute lattice and cell spacing. */
static void test_planar_grain(const renderer_t *renderer, render_pass_t pass, scene_t *scene);

/* Vary one capture input at a time with ripples and a surface override enabled. */
static void test_planar_appearance(const renderer_t *renderer, render_pass_t pass,
                                   scene_material_t *material);

/* Replacing a resident instance buffer invalidates the mirrored image. */
static void test_planar_batch(const renderer_t *renderer, render_pass_t pass);

/* Reject malformed inputs even when the saved view is identical. */
static void test_planar_inputs(planar_view_t saved);

/* Verify node-local geometry under a nonuniform scale, rotation and translation. */
static void test_planar_world(void);

/* Parse the same strings for native and browser callers. */
static void test_planar_presets(void);

void test_planar_run(void)
{
    test_planar_content();
    test_planar_requests();
    test_planar_world();
    test_planar_presets();
    planar_view_t saved = {
        .surface = {.point = {0, 2, 0}, .normal = {0, 1, 0}, .strength = 1},
        .camera = mat_translate(vec_make(0, 3, 0)),
        .width_px = 800, .height_px = 600
    };
    mat_perspective_t lens = {
        .fov_y_rad = MAT_PI / 2, .aspect = 4.0f / 3.0f, .near_m = 0.1f, .far_m = 100
    };
    if (!test_check(mat_perspective(&saved.projection, lens) == MAT_OK, "planar lens"))
        return;
    mat4_t mirror = planar_reflection(&saved.surface);
    vec3_t eye = mat_translation(saved.camera);
    vec3_t reflected = mat_mul_point(mirror, eye);
    test_check(test_near_vec(reflected, vec_make(0, 1, 0)), "planar offset eye");
    test_check(test_near_vec(mat_mul_point(mirror, reflected), eye), "planar double reflection");
    test_check(test_near_vec(mat_mul_dir(mirror, vec_up()), vec_make(0, -1, 0)),
               "planar reflect direction");
    test_check(planar_needs_capture(NULL, &saved), "planar first capture");
    test_check(!planar_needs_capture(&saved, &saved), "planar steady");
    test_planar_motion(saved);
    test_planar_invalidations(saved);
    test_planar_inputs(saved);
}

static void test_planar_requests(void)
{
    static renderer_t renderer;
    static scene_t scene;
    mesh_cache_t cache;
    mesh_slot_t slot;
    scene_detail_t detail = {
        .cache = &cache, .count = 1, .radius_m = 1, .max_error_px = 20,
        .levels = {{.slot = 0, .error_m = 1}}
    };
    nn_ref_t root = {0};
    mesh_t coarse = {.vao = 1, .index_count = 3, .radius_m = 1};
    texture_t mask = {.id = 1};
    if (!test_check(mesh_cache_init(&cache, &slot, 1, 0) == MESH_OK &&
                    scene_init(&scene) == SCENE_OK &&
                    scene_present_root(&scene, &root, vec_make(0, 0, -10)) == SCENE_OK &&
                    scene_set_drawable(&scene, root.slot, coarse, mask) == SCENE_OK &&
                    scene_set_detail(&scene, root.slot, &detail) == SCENE_OK,
                    "detail request fixture with only coarse mesh resident"))
        return;
    renderer.planar.target.framebuffer = 1;
    test_check(render_requested_level(NULL, root) == SCENE_MAX_LODS &&
               render_requested_level(&renderer, root) == SCENE_MAX_LODS,
               "no requests before the first draw");
    test_planar_views(&renderer, &scene, root);
}

static void test_planar_views(renderer_t *renderer, scene_t *scene, nn_ref_t root)
{
    mat_perspective_t lens = {.fov_y_rad = MAT_PI / 2, .aspect = 1, .near_m = 0.1f, .far_m = 100};
    draw_view_t distant = {.view = mat_identity(), .height_px = 200};
    if (!test_check(mat_perspective(&distant.projection, lens) == MAT_OK, "detail lens"))
        return;
    draw_view_t close = distant;
    close.view = mat_translate(vec_make(0, 0, 7));
    test_check(render_collect_view(renderer, scene, distant, false) == RENDER_OK &&
               render_requested_level(renderer, root) == 1, "coarse request in main view");
    test_check(render_collect_view(renderer, scene, close, true) == RENDER_OK &&
               renderer->planar.queue.history[root.slot].level == 1 &&
               render_requested_level(renderer, root) == 0, "mirror wants missing fine mesh");
    nn_ref_t stale = root;
    ++stale.generation;
    test_check(render_requested_level(renderer, stale) == SCENE_MAX_LODS &&
               render_requested_level(renderer, NN_REF_NONE) == SCENE_MAX_LODS,
               "requests belong to the matching node generation");
    test_check(render_collect_view(renderer, scene, distant, false) == RENDER_OK &&
               render_requested_level(renderer, root) == 1,
               "an allocated mirror skipped this frame cannot keep a fine mesh resident");
    test_check(render_collect_view(renderer, scene, close, false) == RENDER_OK &&
               render_collect_view(renderer, scene, distant, true) == RENDER_OK &&
               render_requested_level(renderer, root) == 0, "main view requests finer level");
    test_check(scene_remove(scene, root.slot) == SCENE_OK &&
               render_collect_view(renderer, scene, distant, false) == RENDER_OK &&
               render_requested_level(renderer, root) == SCENE_MAX_LODS,
               "a shorter scene cannot request the previous frame's decoration");
}

static void test_planar_content(void)
{
    static renderer_t renderer;
    static scene_t scene;
    appearance_t view = appearance_default();
    planar_surface_t mirror = {.node = {.slot = 1}};
    render_pass_t pass = {.scene = &scene, .planar = &mirror, .appearance = &view};
    renderer.planar.queue.count = 1;
    draw_entry_t *entry = &renderer.planar.queue.entries[0];
    *entry = (draw_entry_t){.visible = true, .model = mat_identity()};
    scene.nodes[0].material = scene_material_default();
    uint64_t original = render_planar_content(&renderer, &pass);
    view.image.contrast = 0.5f;
    view.image.saturation = 0.75f;
    pass.time_s = 42;
    test_check(render_planar_content(&renderer, &pass) == original,
               "display controls and an idle clock reuse the linear mirror");
    view = appearance_default();
    entry->mesh.vao = 1;
    test_check(render_planar_content(&renderer, &pass) != original, "replacement mesh in mirror");
    entry->mesh.vao = 0;
    entry->mesh.index_count = 3;
    test_check(render_planar_content(&renderer, &pass) != original, "mirror mesh index count");
    entry->mesh.index_count = 0;
    entry->radius_m = 1;
    test_check(render_planar_content(&renderer, &pass) != original, "mirror draw radius");
    entry->radius_m = 0;
    entry->model = mat_rotate_y(0.2f);
    test_check(render_planar_content(&renderer, &pass) != original,
               "changing presentation pose without a simulation step updates mirror");
    entry->model = mat_identity();
    scene.nodes[0].material.override_surface = true;
    scene.nodes[0].material.surface = view.surface;
    scene.nodes[0].material.surface.albedo = 0.25f;
    test_check(render_planar_content(&renderer, &pass) != original, "new material in mirror");
    test_planar_appearance(&renderer, pass, &scene.nodes[0].material);
    test_planar_finish(&renderer, &pass, &scene.nodes[0].material);
    test_planar_shadow(&renderer, pass);
    test_planar_grain(&renderer, pass, &scene);
}

static void test_planar_grain(const renderer_t *renderer, render_pass_t pass, scene_t *scene)
{
    scene_grain_t *grain = &scene->nodes[0].material.grain;
    uint64_t off = render_planar_content(renderer, &pass);
    grain->cell_m = 0.125f;
    scene->origin.x += 1;
    test_check(render_planar_content(renderer, &pass) == off, "inactive grain reuses mirror");
    grain->strength = 1;
    uint64_t active = render_planar_content(renderer, &pass);
    test_check(active != off, "grain enabled in mirror");
    grain->strength = 0.5f;
    test_check(render_planar_content(renderer, &pass) != active, "mirror grain strength");
    grain->strength = 1;
    grain->cell_m = 0.25f;
    test_check(render_planar_content(renderer, &pass) != active, "mirror grain scale");
    grain->cell_m = 0.125f;
    scene->origin.x += 1;
    test_check(render_planar_content(renderer, &pass) != active, "mirror grain X origin");
    scene->origin.x -= 1;
    scene->origin.z += 1;
    test_check(render_planar_content(renderer, &pass) != active, "mirror grain Z origin");
}

static void test_planar_shadow(const renderer_t *renderer, render_pass_t pass)
{
    pass.env.shadow.strength = 1;
    pass.env.shadow.cache_revision = 1;
    uint64_t original = render_planar_content(renderer, &pass);
    pass.env.shadow.cache_revision++;
    test_check(render_planar_content(renderer, &pass) != original, "mirror shadow revision");
    light_t lamp = {.range_m = 2};
    pass.local_lights = (light_list_t){.lights = &lamp, .count = 1};
    original = render_planar_content(renderer, &pass);
    pass.clustered_lights = true;
    test_check(render_planar_content(renderer, &pass) != original, "mirror clustered lights");
}

static void test_planar_appearance(const renderer_t *renderer, render_pass_t pass,
                                   scene_material_t *material)
{
    appearance_t view = appearance_default();
    view.water.ripple = 0.25f;
    pass.appearance = &view;
    uint64_t key = render_planar_content(renderer, &pass);
    const struct { float *field; const char *label; } changes[] = {
        {&view.surface.albedo, "mirror view albedo"},
        {&view.surface.roughness, "mirror view roughness"},
        {&view.surface.dielectric_f0, "mirror view reflectance"},
        {&view.lighting.sun, "mirror sun"},
        {&view.lighting.sky, "mirror sky"},
        {&view.lighting.local, "mirror local lights"},
        {&view.water.tint.x, "mirror water tint"},
        {&view.water.ripple, "mirror ripple strength"},
        {&pass.time_s, "mirror ripple time"},
        {&material->surface.albedo, "mirror override albedo"},
        {&material->surface.roughness, "mirror override roughness"},
        {&material->surface.dielectric_f0, "mirror override reflectance"}
    };
    for (size_t i = 0; i < sizeof(changes) / sizeof(changes[0]); i++) {
        float saved = *changes[i].field;
        *changes[i].field = 0.5f;
        test_check(render_planar_content(renderer, &pass) != key, changes[i].label);
        *changes[i].field = saved;
    }
    material->water = true;
    test_check(render_planar_content(renderer, &pass) != key, "mirror water material");
    material->water = false;
    view.lighting.light_props = true;
    test_check(render_planar_content(renderer, &pass) != key, "mirror prop lighting");
    test_planar_batch(renderer, pass);
}

static void test_planar_batch(const renderer_t *renderer, render_pass_t pass)
{
    render_batch_t batch = {.count = 1, .material = scene_material_default()};
    pass.batches = &batch;
    pass.batch_count = 1;
    uint64_t key = render_planar_content(renderer, &pass);
    batch.material.water = true;
    test_check(render_planar_content(renderer, &pass) != key, "mirror batch material");
    render_resident_t resident = {.vbo = 1};
    batch.resident = &resident;
    key = render_planar_content(renderer, &pass);
    resident.vbo++;
    test_check(render_planar_content(renderer, &pass) != key, "mirror instance replacement");
}

static void test_planar_finish(const renderer_t *renderer, const render_pass_t *pass,
                               scene_material_t *material)
{
    uint64_t key = render_planar_content(renderer, pass);
    material->clearcoat = 1;
    uint64_t coated = render_planar_content(renderer, pass);
    test_check(coated != key, "mirror coat strength");
    material->clearcoat_roughness = 1;
    test_check(render_planar_content(renderer, pass) != coated, "mirror coat roughness");
    material->clearcoat_roughness = 0;
    material->clearcoat = 0;
    material->transmission = 1;
    test_check(render_planar_content(renderer, pass) != key, "mirror transmission");
    material->transmission = 0;
}

static void test_planar_motion(planar_view_t saved)
{
    /* A roll moves a corner on a 500 px radius. Measure cumulative motion against
     * the original capture, including the region between the two preset limits. */
    planar_view_t now = saved;
    now.camera = mat_mul(saved.camera, mat_rotate_z(0.00068f));
    test_check(!planar_needs_capture(&saved, &now), "quality reuses at 0.34 px");
    now.camera = mat_mul(saved.camera, mat_rotate_z(0.00072f));
    test_check(planar_needs_capture(&saved, &now), "quality refreshes at 0.36 px");
    /* Rotate about the (+1,+1) ray, then the opposite ray. Each leaves one
     * corner fixed and moves the diagonally opposite corner by 0.50 px. */
    mat4_t roll = mat_rotate_z(-0.0005f);
    mat4_t turn = mat_mul(mat_rotate_y(0.0005f), mat_rotate_x(0.000666667f));
    now.camera = mat_mul(saved.camera, mat_mul(turn, roll));
    test_check(planar_needs_capture(&saved, &now), "lower left exceeds budget");
    turn = mat_mul(mat_rotate_y(-0.0005f), mat_rotate_x(-0.000666667f));
    now.camera = mat_mul(saved.camera, mat_mul(turn, roll));
    test_check(planar_needs_capture(&saved, &now), "upper right exceeds budget");
    now.surface.preset = PLANAR_PERFORMANCE;
    now.camera = mat_mul(saved.camera, mat_rotate_z(0.00148f));
    test_check(!planar_needs_capture(&saved, &now), "performance reuses at 0.74 px");
    now.camera = mat_mul(saved.camera, mat_rotate_z(0.00152f));
    test_check(planar_needs_capture(&saved, &now), "performance refreshes at 0.76 px");
    now = saved;
    now.surface.preset = PLANAR_ULTRA;
    test_check(planar_needs_capture(&saved, &now), "ultra refreshes a stationary view");
    now = saved;
    now.camera = mat_mul(saved.camera, mat_rotate_y(MAT_PI));
    test_check(planar_needs_capture(&saved, &now), "rays behind saved eye");
    now = saved;
    now.camera = mat_translate(vec_make(0, 3, 0.0001f));
    test_check(planar_needs_capture(&saved, &now), "translation requires depth");
}

static void test_planar_invalidations(planar_view_t saved)
{
    planar_view_t now = saved;
    now.projection.m[0] *= 1.01f;
    test_check(planar_needs_capture(&saved, &now), "new projection");
    now = saved;
    now.height_px++;
    test_check(planar_needs_capture(&saved, &now), "resized target");
    now = saved;
    now.floating = true;
    test_check(planar_needs_capture(&saved, &now), "changed target format");
    now = saved;
    now.surface.point.y++;
    test_check(planar_needs_capture(&saved, &now), "moved plane");
    now = saved;
    now.surface.normal = vec_normalize(vec_make(0.01f, 1, 0));
    test_check(planar_needs_capture(&saved, &now), "tilted plane");
    now = saved;
    now.surface.node.slot++;
    test_check(planar_needs_capture(&saved, &now), "different receiver slot");
    now = saved;
    now.surface.node.generation++;
    test_check(planar_needs_capture(&saved, &now), "recycled slot");
    now = saved;
    now.content++;
    test_check(planar_needs_capture(&saved, &now), "changed draw state");
    now = saved;
    now.indirect_revision++;
    test_check(planar_needs_capture(&saved, &now), "changed indirect light");
    now = saved;
    now.surface.revision = UINT64_MAX;
    test_check(planar_needs_capture(&now, &saved), "caller revision rollover");
}

static void test_planar_inputs(planar_view_t saved)
{
    planar_view_t now = saved;
    now.surface.preset = (planar_preset_t)(PLANAR_ULTRA + 1);
    test_check(!planar_is_valid(&now.surface), "reject unknown preset");
    now = saved;
    now.surface.strength = 1.5f;
    test_check(!planar_is_valid(&now.surface), "reject excessive strength");
    now.surface.strength = -0.1f;
    test_check(!planar_is_valid(&now.surface), "reject negative strength");
    now.surface.strength = NAN;
    test_check(!planar_is_valid(&now.surface), "reject NaN strength");
    now = saved;
    now.surface.normal = vec_zero();
    test_check(planar_needs_capture(&now, &now), "no reuse with zero normal");
    test_check(!planar_is_valid(&now.surface), "reject degenerate plane");
    now = saved;
    now.surface.point.z = NAN;
    test_check(!planar_is_valid(&now.surface), "reject nonfinite point");
    now = saved;
    now.width_px = 0;
    test_check(planar_needs_capture(&now, &now), "no reuse at zero width");
    now = saved;
    now.height_px = 0;
    test_check(planar_needs_capture(&now, &now), "no reuse at zero height");
    now = saved;
    now.projection.m[0] = -now.projection.m[0];
    test_check(!planar_needs_capture(&now, &now), "reuse horizontally mirrored projection");
}

static void test_planar_world(void)
{
    planar_surface_t local = {
        .point = {1, 0, 0}, .normal = vec_normalize(vec_make(1, 1, 0)),
        .strength = 0.5f, .preset = PLANAR_PERFORMANCE, .revision = 9, .node = {.slot = 3}
    };
    mat4_t pose = mat_from_trs(vec_make(3, 4, 5), vec_make(0, 0, MAT_PI / 2),
                               vec_make(2, 1, 1));
    planar_surface_t surface = {0};
    test_check(planar_world(&surface, &local, pose), "resolve local mirror");
    test_check(test_near_vec(surface.point, vec_make(3, 6, 5)), "transform mirror point");
    vec3_t expected = vec_normalize(vec_make(-2, 1, 0));
    test_check(test_near_vec(surface.normal, expected), "apply inverse transpose to normal");
    test_check(surface.node.slot == 3 && surface.revision == 9 && surface.strength == 0.5f &&
               surface.preset == PLANAR_PERFORMANCE, "retain mirror identity and settings");
    test_check(!planar_world(&surface, &local, mat_scale(vec_zero())), "reject singular pose");
}

static void test_planar_presets(void)
{
    planar_preset_t value = PLANAR_ULTRA;
    test_check(planar_preset_parse(&value, "quality") && value == PLANAR_QUALITY, "quality");
    test_check(planar_preset_parse(&value, "performance") && value == PLANAR_PERFORMANCE,
               "performance");
    test_check(planar_preset_parse(&value, "ultra") && value == PLANAR_ULTRA, "ultra");
    test_check(!planar_preset_parse(&value, "qualityx") && value == PLANAR_ULTRA,
               "reject unrecognised name without changing preset");
    test_check(!planar_preset_parse(NULL, "quality") && !planar_preset_parse(&value, NULL),
               "reject missing preset arguments");
}
