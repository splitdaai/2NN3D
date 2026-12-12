#include "gl.h"
#include "nn3d/asset.h"
#include "nn3d/mesh_gpu.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>
#define API EMSCRIPTEN_KEEPALIVE
#define ASSETS "/assets/"
#else
#ifdef _WIN32
#define API __declspec(dllexport)
#else
#define API
#endif
#define ASSETS "engine/tests/assets/road/"
#endif
#define V vec_make
#define REQUIRE(c)                                                                                 \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "lab failure at %d\n", __LINE__);                                      \
            return -__LINE__;                                                                      \
        }                                                                                          \
    } while (0)
static renderer_t renderer;
static pipeline_t pipe_state;
static scene_t scene;
static camera_t camera;
static mesh_t sphere, low, plate, blade, signal, rig;
static texture_t checker, flat, grey;
static asset_t *block, *actor;
static mat4_t bones[PIPE_JOINTS];
static pipe_instance_t grass[20736];
static pipe_cell_t cells[36];
static pipe_batch_t meadow;
static bool make_sphere(mesh_t *out, int n)
{
    mesh_vertex_t vertices[5000];
    uint32_t indices[26000];
    pipe_extra_t ext[5000] = {0};
    size_t len = 0, count = 0;
    for (int y = 0; y <= n; y++)
        for (int x = 0; x <= 2 * n; x++) {
            float u = (float)x / (2.f * (float)n), v = (float)y / (float)n, a = u * 6.2831853f,
                  b = v * 3.14159265f;
            float i = cosf(a) * sinf(b), j = cosf(b), k = sinf(a) * sinf(b);
            vertices[len++] = (mesh_vertex_t){i, j, k, i, j, k, u, v};
            if (y && x) {
                uint32_t d = (uint32_t)len - 1, c = d - 1, b1 = d - (uint32_t)(2 * n + 1),
                         a1 = b1 - 1;
                indices[count++] = a1;
                indices[count++] = b1;
                indices[count++] = c;
                indices[count++] = b1;
                indices[count++] = d;
                indices[count++] = c;
            }
        }
    mesh_cpu_t m = {vertices, indices, len, count};
    return pipe_tangents(&m, ext) && pipe_upload(out, &m, ext);
}
API int start_lab(void)
{
#ifdef __EMSCRIPTEN__
    EmscriptenWebGLContextAttributes cfg;
    emscripten_webgl_init_context_attributes(&cfg);
    cfg.majorVersion = 2;
    cfg.alpha = 0;
    cfg.antialias = 0;
    cfg.preserveDrawingBuffer = 1;
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_create_context("#canvas", &cfg);
    REQUIRE(ctx > 0 && !emscripten_webgl_make_context_current(ctx));
#endif
    REQUIRE(!render_init(&renderer));
    REQUIRE(!pipeline_init(&pipe_state));
    REQUIRE(make_sphere(&sphere, 32) && make_sphere(&low, 6));
    mesh_vertex_t v[] = {{-1, 0, -1, 0, 1, 0, 0, 0},
                         {1, 0, -1, 0, 1, 0, 1, 0},
                         {1, 0, 1, 0, 1, 0, 1, 1},
                         {-1, 0, 1, 0, 1, 0, 0, 1}};
    uint32_t id[] = {0, 2, 1, 0, 3, 2};
    mesh_cpu_t plane = {v, id, 4, 6};
    REQUIRE(pipe_upload(&plate, &plane, NULL));
    mesh_vertex_t leaf[] = {{-.065f, 0, 0, 0, 1, 0, 0, 0},
                            {.065f, 0, 0, 0, 1, 0, 1, 0},
                            {.07f, .48f, 0, 0, 1, 0, .5f, 1}};
    mesh_cpu_t m = {leaf, id, 3, 3};
    REQUIRE(pipe_upload(&blade, &m, NULL));
    terrain_t t = {0};
    REQUIRE(!terrain_init_flat(&t, 33, 1, 0));
    pipe_scatter_t placement = {31, 144, 24, 24, .04f, -1, 1, .9f, 1, NULL, 0, 0};
    meadow.mesh = blade;
    meadow.instances = grass;
    meadow.cells = cells;
    meadow.distance = 22;
    meadow.revision = 1;
    REQUIRE(
        pipe_scatter(&t, placement, grass, 20736, cells, 36, &meadow.count, &meadow.cell_count));
    terrain_deinit(&t);
    REQUIRE(!asset_create(&block, ASSETS "Signal.glb"));
    REQUIRE(!asset_create(&actor, ASSETS "RiggedSimple.glb"));
    REQUIRE(pipe_upload(&signal, &block->parts[0].mesh, block->parts[0].extra));
    REQUIRE(pipe_upload(&rig, &actor->parts[0].mesh, actor->parts[0].extra));
    asset_image_t im = block->parts[0].maps[0];
    checker = pipe_texture(im.pixels, im.w, im.h, true);
    const unsigned char rgb[] = {128, 128, 255, 255};
    flat = pipe_texture(rgb, 1, 1, false);
    const unsigned char midgrey[] = {128, 128, 128, 255};
    grey = pipe_texture(midgrey, 1, 1, true);
    REQUIRE(grey.id);
    REQUIRE(checker.id && flat.id);
    printf("Device %s\n", render_device_name());
    return 0;
}
static size_t add(mesh_t m, vec3_t pos, float size, vec3_t color)
{
    size_t k = NN_NONE;
    scene_add(&scene, &k, NN_NONE);
    scene_set_position(&scene, k, pos);
    scene_set_scale(&scene, k, V(size, size, size));
    scene_set_drawable(&scene, k, m, texture_empty());
    scene.nodes[k].material.tint = color;
    return k;
}
static void cube(vec3_t pos, float size, float yaw, vec3_t tint)
{
    size_t k = add(signal, pos, size, tint);
    scene_set_euler(&scene, k, V(0, yaw, 0));
    pipe_state.items[k].surface =
        (pipe_surface_t){.pbr = true, .roughness = .32f, .metallic = .26f};
}
API int frame(int which, int variant, float time)
{
    pipeline_t *p = &pipe_state;
    memset(p->items, 0, sizeof(p->items));
    p->batch_count = 0;
    p->sky = V(.16f, .21f, .32f);
    p->sun = V(1, .88f, .7f);
    p->intensity = 3.5f;
    p->curve = PIPE_ACES;
    p->hdr = true;
    p->force_ldr = false;
    p->exposure = 1;
    p->filtered = true;
    p->dither = false;
    scene_init(&scene);
    size_t cam;
    scene_add(&scene, &cam, NN_NONE);
    camera.cfg.lens = (camera_lens_t){.74f, .1f, 100};
    camera.follow = NN_REF_NONE;
    scene_capture_ref(&scene, &camera.node, cam);
    render_pass_t pass = {
        .scene = &scene, .camera = &camera, .pipeline = p, .width_px = 800, .height_px = 450};
    pass.env.clear_color = V(.023f, .047f, .099f);
    pass.env.fog_color = V(.31f, .52f, .84f);
    pass.env.light_dir = V(.86f, -1, -.55f);
    pass.env.shadow = (shadow_cfg_t){{0, 0, 0}, 9, .00008f, .93f};
    vec3_t eye = V(0, 3.6f, 9), target = V(0, 1, 0);
    size_t floor_id = add(plate, V(0, 0, 0), 15, V(.097f, .14f, .22f));
    scene.nodes[floor_id].material.fog_per_m = .008f;
    p->items[floor_id].surface.no_shadow = which != 3;
    if (which == 1 && variant >= 3) {
        /* A smaller plate lies entirely behind the opaque foreground plate. */
        eye = V(0, 6, .001f);
        target = vec_zero();
        pass.env.shadow.strength = 0;
        scene_set_scale(&scene, floor_id, V(1.5f, 1, 1.5f));
        if (variant == 3) {
            size_t k = add(plate, V(0, -1, 0), 1, V(1, 0, 0));
            p->items[k].surface = (pipe_surface_t){.blend = PIPE_BLEND, .opacity = .6f};
        }
    } else if (which == 1) {
        eye = V(0, 2, 8);
        for (int j = 0; j < 2; j++) {
            int i = variant == 1 ? 1 - j : j;
            size_t k = add(sphere, V(i ? .56f : -.56f, 1.45f, i ? .65f : -.65f), 1.39f,
                           i ? V(.03f, .65f, .92f) : V(1, .12f, .035f));
            p->items[k].surface = (pipe_surface_t){
                .blend = PIPE_BLEND, .opacity = .42f, .pbr = true, .roughness = .34f};
        }
        for (int i = -2; i <= 2; i++) {
            size_t k = add(sphere, V((float)i * 2.3f, .77f, -2.6f), .77f, V(1, .48f, .07f));
            p->items[k].surface =
                (pipe_surface_t){.pbr = true, .metallic = .55f, .roughness = .27f};
            p->items[k].count = 2;
            p->items[k].lod[0] = low;
            p->items[k].threshold[0] = variant == 2 ? 1 : 75;
        }
    } else if (which == 2) {
        eye = V(0, 1.6f, 10);
        target = V(0, .6f, 0);
        p->intensity = 1.4f;
        p->batches = &meadow;
        p->batch_count = 1;
        p->wind_dir = V(1, 0, .28f);
        p->wind_strength = variant == 1 ? 0 : .92f;
        p->wind_time = time + (variant == 2 ? 1 : 0);
        meadow.distance = variant == 4 ? 60 : 22;
        if (variant == 4) {
            eye = V(0, 32, 13);
            target = vec_zero();
        }
        scene.nodes[floor_id].material.tint = V(.05f, .13f, .022f);
        cube(V(-1.2f, .88f, 1.5f), .88f, .4f, V(1, .45f, .1f));
        cube(V(1.36f, .65f, -.5f), .65f, -.32f, V(.04f, .47f, .77f));
    } else if (which == 3) {
        eye = V(3.5f, 4, 6);
        target = V(.65f, .55f, -.75f);
        p->filtered = variant != 1;
        pass.env.shadow.radius_m = 22;
        if (variant == 2)
            pass.env.shadow.strength = 0;
        scene_set_euler(&scene, floor_id, V(.11f, 0, 0));
        cube(V(0, 1, 0), 1, .24f, V(.91f, .31f, .055f));
        if (variant == 3 || variant == 4)
            scene.nodes[2].visible = false;
        if (variant == 4)
            pass.env.shadow.strength = 0;
    } else if (which == 4 && variant >= 5) {
        /* A perpendicular white light isolates the sRGB decode/encode path. */
        eye = V(0, 6, .1f);
        target = vec_zero();
        pass.env.shadow.strength = 0;
        pass.env.light_dir = V(0, -1, 0);
        scene.nodes[floor_id].material = (scene_material_t){.tint = {1, 1, 1}};
        p->sun = V(1, 1, 1);
        p->sky = vec_zero();
        p->intensity = variant == 8 ? 4 : 1;
        p->curve = variant == 8 ? PIPE_ACES : PIPE_NONE;
        p->exposure = variant == 6 ? 2 : variant == 7 ? 0 : 1;
        if (variant != 8)
            scene.nodes[floor_id].texture = grey;
    } else if (which == 4) {
        p->curve = variant == 1 ? PIPE_NONE : variant == 2 ? PIPE_AGX : PIPE_ACES;
        p->force_ldr = variant == 3;
        p->dither = variant == 4;
        for (int i = -3; i <= 3; i++) {
            size_t k = add(sphere, V(1.6f * (float)i, 1, 0), .73f, V(.02f, .03f, .04f));
            p->items[k].surface = (pipe_surface_t){.emission = {1, .24f, .034f},
                                                   .emissive_strength = exp2f((float)i * 1.5f),
                                                   .pbr = true,
                                                   .roughness = .28f};
        }
    } else if (which == 5) {
        eye = V(0, 2.7f, 9.4f);
        target = V(0, 2.32f, 0);
        p->intensity = 5;
        for (int j = 0; j < 3; j++)
            for (int i = 0; i < 7; i++) {
                size_t k = add(sphere, V(1.57f * (float)(i - 3), .74f + 1.58f * (float)j, 0), .72f,
                               j == 1 ? V(.045f, .49f, .73f) : V(.96f, .42f, .08f));
                p->items[k].surface = (pipe_surface_t){
                    .pbr = true, .metallic = .5f * (float)j, .roughness = .12f + .14f * (float)i};
                if (variant == 1)
                    p->items[k].surface.normal = flat;
            }
    } else if (which == 6 || which == 7) {
        asset_t *a = which == 6 ? block : actor;
        size_t slots[SCENE_MAX_NODES], needed, parent;
        scene_add(&scene, &parent, NN_NONE);
        REQUIRE(!asset_attach(a, &scene, parent, slots, &needed));
        size_t k = slots[0];
        pipe_item_t *item = p->items + k;
        scene_set_drawable(&scene, k, which == 6 ? signal : rig,
                           which == 6 ? checker : texture_empty());
        item->surface = a->parts[0].surface;
        if (which == 6) {
            scene_set_position(&scene, parent, V(0, 1.4f, 0));
            scene_set_scale(&scene, parent, V(1.4f, 1.4f, 1.4f));
            scene_set_euler(&scene, parent, V(0, .45f + time * .3f, 0));
            eye = V(0, 3.6f, 6.4f);
            target = V(0, 1.4f, 0);
        } else {
            asset_pose_t pose[PIPE_JOINTS];
            REQUIRE(asset_sample(actor, 0, time, true, pose));
            asset_update(actor, variant ? NULL : pose);
            item->bone_count = asset_palette(actor, 0, bones);
            item->bones = bones;
            REQUIRE(item->bone_count == 2);
            scene_set_position(&scene, parent, V(0, 4.21f, 0));
            scene.nodes[k].material.tint = V(.07f, .62f, .76f);
            item->surface.roughness = .32f;
            item->surface.metallic = .26f;
            eye = V(5, 6, 13);
            target = V(0, 4.2f, 0);
            pass.env.shadow.radius_m = 13;
        }
    } else
        return -1;
    mat4_t world;
    REQUIRE(!mat_camera_world(&world, eye, target, vec_up()));
    scene_set_local(&scene, cam, world);
    scene_update(&scene);
    REQUIRE(render_draw(&renderer, &pass) == RENDER_OK);
    return 0;
}
API int metric(int i)
{
    switch (i) {
    case 0:
        return (int)renderer.stats.draw_calls;
    case 1:
        return (int)renderer.stats.triangles;
    case 2:
        return (int)pipe_state.instances;
    case 3:
        return (int)pipe_state.cells;
    case 4:
        return (int)pipe_state.binds;
    default:
        return (int)pipe_state.float_target;
    }
}
API void readback(unsigned char *pixels)
{
    glReadPixels(0, 0, 800, 450, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}
API void stop_lab(void)
{
    texture_deinit(&checker);
    texture_deinit(&flat);
    texture_deinit(&grey);
    asset_destroy(block);
    asset_destroy(actor);
    mesh_deinit(&sphere);
    mesh_deinit(&low);
    mesh_deinit(&plate);
    mesh_deinit(&blade);
    mesh_deinit(&signal);
    mesh_deinit(&rig);
    pipeline_deinit(&pipe_state);
    render_deinit(&renderer);
}
