/* Compare two independently shaded triangles with a single tinted scene drawable. */
#include <stdio.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum { TINT_LEFT, TINT_RIGHT, TINT_ASSEMBLY, TINT_WITNESS, TINT_NODES };

typedef struct {
    render_parts_t parts;
    mesh_t meshes[TINT_NODES];
    size_t nodes[TINT_NODES];
    texture_t map;
} tint_test_t;

static const vec3_t TINT_COLORS[TINT_NODES] = {
    {1.5f, 0.125f, 0}, {0, 0.25f, 1.25f}, {1, 1, 1}, {0, 1, 0}
};

/* Borrow the two faces separately and together. A failed borrow must leave the owner usable. */
static bool tint_upload(tint_test_t *test, const render_batch_t *ordinary);

/* Place the ordinary green witness last, after either representation of the coloured quad. */
static bool tint_scene(tint_test_t *test, scene_t *scene, bool shadows);

/* Switch representation and compare the image, draw count and submitted triangle count. */
static bool tint_match(tint_test_t *test, scene_t *scene, render_pass_t pass, game_t *game);

/* Require all three primary colours so a missing mesh or a blank image cannot pass. */
static bool tint_visible(const gpu_frame_t *frame);

gpu_status_t gpu_check_tints(game_t *game, scene_t *scene, render_pass_t pass)
{
    tint_test_t test = {0};
    const uint8_t pixels[] = {0, 0, 0, 0, 165, 152, 172, 255};
    texture_rgba8_t stripe = {pixels, sizeof(pixels), 2, 1};
    bool ok = texture_upload_rgba(&test.map, stripe, TEXTURE_SRGB) == TEXTURE_OK &&
              tint_upload(&test, pass.batches);
    test.meshes[TINT_WITNESS] = pass.batches[0].mesh;
    pass.batches = NULL;
    pass.batch_count = 0;
    for (size_t i = 0; ok && i < TINT_NODES; ++i) {
        texture_t texture = i == TINT_WITNESS ? game->white : test.map;
        size_t *node = &test.nodes[i];
        ok = scene_add(scene, node, NN_NONE) == SCENE_OK &&
             scene_set_drawable(scene, *node, test.meshes[i], texture) == SCENE_OK;
    }
    ok = ok && tint_scene(&test, scene, false) && tint_match(&test, scene, pass, game);
    pass.env.shadow = (shadow_cfg_t){
        .center = {.z = -5}, .radius_m = 12, .strength = 1, .filtered = true
    };
    ok = ok && tint_scene(&test, scene, true) && tint_match(&test, scene, pass, game);
    for (size_t i = 0; ok && i < TINT_NODES; ++i)
        ok = scene_remove(scene, test.nodes[i]) == SCENE_OK;
    mesh_deinit(&test.meshes[TINT_LEFT]);
    mesh_deinit(&test.meshes[TINT_RIGHT]);
    texture_deinit(&test.map);
    render_parts_deinit(&test.parts);
    printf("%s scene part tints, texture, shadow and ordinary mesh\n", ok ? "PASS" : "FAIL");
    return ok ? GPU_OK : GPU_ERR_PICTURE;
}

static bool tint_upload(tint_test_t *test, const render_batch_t *ordinary)
{
    mesh_vertex_t vertices[] = {
        {.px = -1, .py = -1, .nz = 1, .u = 0.25f}, {.px = 1, .py = -1, .nz = 1, .u = 0.75f},
        {.px = 1, .py = 1, .nz = 1, .u = 0.75f}, {.px = -1, .py = 1, .nz = 1, .u = 0.25f}
    };
    uint32_t order[][3] = {{0, 1, 2}, {0, 2, 3}};
    render_parts_t *parts = &test->parts;
    mesh_t *joined = &test->meshes[TINT_ASSEMBLY];
    if (render_parts_init(parts, 8, 6) != RENDER_OK)
        return false;
    for (size_t i = 0; i < 2; ++i) {
        mesh_cpu_t source = {vertices, order[i], 4, 3};
        if (mesh_upload(&test->meshes[i], &source) != MESH_OK ||
            render_parts_drawable(parts, joined) != RENDER_ERR_ARG || mesh_is_live(*joined) ||
            render_parts_append(parts, &source, vec_make(-1, 1, 1)) != RENDER_ERR_ARG ||
            render_parts_append(parts, &source, TINT_COLORS[i]) != RENDER_OK)
            return false;
    }
    if (render_parts_drawable(parts, &test->meshes[0]) != RENDER_ERR_ARG ||
        render_parts_drawable(parts, joined) != RENDER_OK)
        return false;
    render_resident_t resident = {0};
    render_batch_t batch = *ordinary;
    batch.mesh = *joined;
    bool ok = render_parts_finish(parts, &resident, ordinary->instances) == RENDER_ERR_ARG &&
              render_resident_init(&resident, &batch) == RENDER_ERR_ARG;
    render_resident_deinit(&resident);
    return ok;
}

static bool tint_scene(tint_test_t *test, scene_t *scene, bool shadows)
{
    for (size_t i = 0; i < TINT_NODES; ++i) {
        vec3_t at = vec_make(shadows ? -0.75f : -1.25f, 0, -5);
        if (i == TINT_WITNESS)
            at.x = 1.5f;
        scene_material_t material = scene_material_default();
        material.tint = TINT_COLORS[i];
        if (shadows && i != TINT_WITNESS) {
            material.blend = SCENE_CUTOUT;
            material.cutoff = 0.5f;
            material.override_surface = true;
            material.surface = appearance_default().surface;
            material.surface.albedo = 0.8f;
            material.tint = vec_scale(material.tint, 0.5f);
        }
        if (scene_set_position(scene, test->nodes[i], at) != SCENE_OK ||
            scene_set_material(scene, test->nodes[i], material) != SCENE_OK)
            return false;
    }
    return true;
}

static bool tint_match(tint_test_t *test, scene_t *scene, render_pass_t pass, game_t *game)
{
    uint64_t passes = pass.env.shadow.strength > 0 ? 2 : 1;
    for (size_t grouped = 0; grouped <= 1; ++grouped) {
        for (size_t i = 0; i < TINT_WITNESS; ++i) {
            bool visible = (i == TINT_ASSEMBLY) == (grouped != 0);
            if (scene_set_visible(scene, test->nodes[i], visible) != SCENE_OK)
                return false;
        }
        scene_update(scene);
        gpu_frame_t *out = grouped ? &game->candidate : &game->baseline;
        if (gpu_read_pass(&game->renderer, out, &pass) != GPU_OK ||
            game->renderer.stats.draw_calls != (3 - grouped) * passes + GPU_OUTPUT_DRAWS ||
            game->renderer.stats.triangles != 4 * passes + GPU_OUTPUT_TRIANGLES ||
            !tint_visible(out))
            return false;
    }
    return !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static bool tint_visible(const gpu_frame_t *frame)
{
    bool red = false, blue = false, green = false;
    for (size_t i = 0; i < GPU_PIXELS; ++i) {
        const uint8_t *p = frame->pixels[i];
        /* A dielectric highlight can add white to every channel. */
        red |= p[0] > 90 && p[0] > p[1] + 50 && p[0] > p[2] + 50;
        blue |= p[2] > 90 && p[2] > p[0] + 50 && p[2] > p[1] + 50;
        green |= p[1] > 160 && p[1] > p[0] + 50 && p[1] > p[2] + 50;
    }
    return red && blue && green;
}
