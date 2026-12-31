/* indirect.c: red from a static emitter, green from the live sun behind a +Z quad,
 * and a small blue proxy visible in the centre of a polished reflection. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum {
    INDIRECT_CENTER = (GPU_HEIGHT / 2) * GPU_WIDTH + GPU_WIDTH / 2,
    /* At z = -2 with this lens, 36 pixels span 0.39 m of the 0.5 m grid spacing. */
    INDIRECT_OFFSET = 36,
    INDIRECT_RIGHT = INDIRECT_CENTER + INDIRECT_OFFSET,
    INDIRECT_LEFT = INDIRECT_CENTER - INDIRECT_OFFSET - 1,
    INDIRECT_UP = INDIRECT_CENTER + INDIRECT_OFFSET * GPU_WIDTH,
    INDIRECT_CONTRAST = 15,
    INDIRECT_GREEN_DELTA = 8,
    INDIRECT_OUTSIDE = INDIRECT_CENTER + 120
};
static const indirect_bake_t GRID = {.center.z = -2, .spacing_m = 0.5f};
static const indirect_scene_t STATIC_SCENE = {
    .count = 1,
    .spheres = {{.center.z = -1, .radius_m = 0.6f, .emission.x = 1}}
};
static const indirect_scene_t LIVE_SCENE = {
    .count = 2,
    .spheres = {
        {.center.z = -1, .radius_m = 0.4f, .albedo.y = 1},
        {.center.z = -1.5f, .radius_m = 0.05f, .emission.z = 0.6f}
    }
};
static const scene_material_t POLISHED = {
    .tint = {1, 1, 1}, .ggx = true, .metallic = 0.5f, .roughness = 0.25f
};
static const light_t REMOTE_POINT = {
    .position.y = 100, .range_m = 1, .intensity = 1, .color = {1, 1, 1}
};

/* Compare both mesh variants and the fallback colour target. */
static bool indirect_views(game_t *game, gpu_quad_t *quad, bool local);

/* Check baked reach and the response to changing the sun while the receiver faces away. */
static bool indirect_lambert(game_t *game, render_pass_t pass, indirect_t *lights);

/* Compare interpolated samples of a bake with an off-axis emitter. */
static bool indirect_asymmetric(game_t *game, render_pass_t pass);

/* The remote lamp affects the quad only through a newly published diffuse field. */
static bool indirect_dynamic(game_t *game, render_pass_t pass);

/* Move an attached green bounce from the centre towards the right sample. */
static bool indirect_motion(game_t *game, render_pass_t pass, scene_t *scene);

/* Check closest hit, miss, combined light and a byte-identical return to disabled. */
static bool indirect_ggx(game_t *game, render_pass_t pass, indirect_t *lights);

gpu_status_t gpu_check_indirect(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    gpu_quad_t *quad = calloc(1, sizeof(*quad));
    if (!quad)
        return GPU_ERR_ALLOC;
    gpu_status_t status = gpu_quad_init(quad, game, vec_make(2, 2, -2));
    if (status == GPU_OK && (!indirect_views(game, quad, false) ||
                             !indirect_views(game, quad, true)))
        status = GPU_ERR_PICTURE;
    mesh_deinit(&quad->mesh);
    free(quad);
    printf("%s baked, live and reflected proxy light\n", status == GPU_OK ? "PASS" : "FAIL");
    return status;
}

static bool indirect_views(game_t *game, gpu_quad_t *quad, bool local)
{
    indirect_field_t field = {0};
    if (indirect_bake(&field, &STATIC_SCENE, GRID) != INDIRECT_OK)
        return false;
    indirect_t lights = {.field = &field, .scene = LIVE_SCENE};
    render_pass_t pass = {
        .scene = &quad->scene, .camera = &quad->camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir.z = 1, .sun_color.y = 1, .sun_intensity = 1,
                .tone = RENDER_TONE_NONE, .exposure = 1},
        .indirect = &lights, .force_rgba8 = local,
        .local_lights = {.lights = &REMOTE_POINT, .count = local ? 1U : 0U}
    };
    scene_material_t matte = {.tint = {1, 1, 1}};
    if (scene_set_material(&quad->scene, quad->surface, matte) != SCENE_OK ||
        !indirect_lambert(game, pass, &lights) || !indirect_asymmetric(game, pass) ||
        !indirect_dynamic(game, pass) || !indirect_motion(game, pass, &quad->scene))
        return false;
    if (scene_set_material(&quad->scene, quad->surface, POLISHED) != SCENE_OK)
        return false;
    return indirect_ggx(game, pass, &lights);
}

static bool indirect_lambert(game_t *game, render_pass_t pass, indirect_t *lights)
{
    gpu_frame_t *frame = &game->candidate;
    const uint8_t *center = frame->pixels[INDIRECT_CENTER];
    lights->baked = 1;
    if (gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK)
        return false;
    /* Roughly 0.28 linear at the middle, beyond the grid's fade at the far sample. */
    if (center[0] < 125 || center[0] > 162 || center[1] || center[2] ||
        frame->pixels[INDIRECT_OUTSIDE][0])
        return false;
    lights->baked = 0;
    lights->live = 1;
    lights->scene.count = 1;
    if (gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK)
        return false;
    /* The projected green disc covers 0.4 squared in linear light. */
    if (center[0] || center[1] < 108 || center[1] > 114 || center[2])
        return false;
    pass.env.sun_intensity = 0;
    return gpu_read_pass(&game->renderer, frame, &pass) == GPU_OK && center[1] == 0;
}

static bool indirect_asymmetric(game_t *game, render_pass_t pass)
{
    indirect_scene_t source = STATIC_SCENE;
    source.spheres[0].center.x = GRID.spacing_m;
    indirect_field_t field;
    if (indirect_bake(&field, &source, GRID) != INDIRECT_OK)
        return false;
    indirect_t lights = {.baked = 1, .field = &field};
    pass.indirect = &lights;
    gpu_frame_t *frame = &game->candidate;
    if (gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK)
        return false;
    int red = frame->pixels[INDIRECT_RIGHT][0];
    return red > frame->pixels[INDIRECT_UP][0] + INDIRECT_CONTRAST &&
           red > frame->pixels[INDIRECT_LEFT][0] + INDIRECT_CONTRAST;
}

static bool indirect_dynamic(game_t *game, render_pass_t pass)
{
    indirect_source_t source = {
        .grid = GRID,
        .scene = {.count = 1, .spheres = {{.center.z = -1, .radius_m = 0.5f, .albedo.y = 1}}},
        .light_count = 1,
        .lights = {{.position.z = -2, .color = {1, 1, 1}, .intensity = 1, .range_m = 3}}
    };
    indirect_probes_t probes = {0};
    indirect_t lights = {.baked = 1, .field = &probes.field};
    pass.indirect = &lights;
    pass.env.sun_intensity = 0;
    gpu_frame_t *frame = &game->candidate;
    const uint8_t *center = frame->pixels[INDIRECT_CENTER];
    if (indirect_refresh(&probes, &source, INDIRECT_PROBES) != INDIRECT_OK ||
        gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK)
        return false;
    int green = center[1];
    if (center[0] || green < INDIRECT_CONTRAST || center[2] ||
        frame->pixels[INDIRECT_OUTSIDE][1])
        return false;
    source.lights[0] = REMOTE_POINT;
    if (indirect_refresh(&probes, &source, INDIRECT_PROBES - 1) != INDIRECT_OK ||
        gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK || center[1] != green)
        return false;
    return indirect_refresh(&probes, &source, 1) == INDIRECT_OK &&
           gpu_read_pass(&game->renderer, frame, &pass) == GPU_OK && !center[1];
}

static bool indirect_motion(game_t *game, render_pass_t pass, scene_t *scene)
{
    indirect_t lights = {.live = 1, .scene = LIVE_SCENE};
    lights.scene.count = 1;
    indirect_sphere_t *sphere = &lights.scene.spheres[0];
    sphere->attached = true;
    pass.indirect = &lights;
    size_t node = NN_NONE;
    if (scene_add(scene, &node, NN_NONE) != SCENE_OK ||
        scene_capture_ref(scene, &sphere->node, node) != SCENE_OK)
        return false;
    gpu_frame_t *frame = &game->candidate;
    scene_update(scene);
    if (gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK)
        return false;
    int center = frame->pixels[INDIRECT_CENTER][1];
    int right = frame->pixels[INDIRECT_RIGHT][1];
    if (scene_set_position(scene, node, vec_make(GRID.spacing_m, 0, 0)) != SCENE_OK)
        return false;
    scene_update(scene);
    return gpu_read_pass(&game->renderer, frame, &pass) == GPU_OK &&
           center > frame->pixels[INDIRECT_CENTER][1] + INDIRECT_GREEN_DELTA &&
           frame->pixels[INDIRECT_RIGHT][1] > right + INDIRECT_GREEN_DELTA &&
           scene_remove(scene, node) == SCENE_OK;
}

static bool indirect_ggx(game_t *game, render_pass_t pass, indirect_t *lights)
{
    gpu_frame_t *frame = &game->candidate;
    const uint8_t *center = frame->pixels[INDIRECT_CENTER];
    const uint8_t *miss = frame->pixels[INDIRECT_OUTSIDE];
    pass.env.sky_ambient.x = 0.05f;
    *lights = (indirect_t){.field = lights->field, .scene = LIVE_SCENE};
    if (gpu_read_pass(&game->renderer, &game->baseline, &pass) != GPU_OK)
        return false;
    lights->reflection = 1;
    if (gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK)
        return false;
    /* The blue sphere is nearer despite coming last. The miss retains the red sky. */
    if (center[0] > 25 || center[1] || center[2] < 125 || center[2] > 140 ||
        miss[0] < 39 || miss[1] || miss[2])
        return false;
    lights->baked = 1;
    lights->live = 1;
    if (gpu_read_pass(&game->renderer, frame, &pass) != GPU_OK ||
        center[0] < 85 || center[1] < 75 || center[2] < 125)
        return false;
    lights->baked = 2;
    if (render_draw(&game->renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.indirect = NULL;
    return gpu_read_pass(&game->renderer, frame, &pass) == GPU_OK &&
           memcmp(frame->pixels, game->baseline.pixels, sizeof(frame->pixels)) == 0;
}
