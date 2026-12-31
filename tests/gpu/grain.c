/* Compare a white terrain patch under a straight-down camera at two altitudes. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"

enum { GRAIN_SHIFT_PX = 20, GRAIN_TOLERANCE = 2, GRAIN_MIN_CHANGED = GPU_PIXELS / 4 };
static const float GRAIN_HEIGHT_M = 3;
static const scene_grain_t GRAIN_FINE = {.cell_m = 0.125f, .strength = 1};

/* Point both the receiver and camera down, leaving a flat XZ patch under the eye. */
static bool grain_setup(gpu_quad_t *quad);

/* Submit a Lambert material with the supplied effect and read one full frame. */
static bool grain_read(game_t *game, gpu_quad_t *quad, scene_grain_t grain, gpu_frame_t *out);

/* Count visible differences over the overlap when sampling the second frame at (x+dx, y+dy). */
static size_t grain_differences(const gpu_frame_t *a, const gpu_frame_t *b, size_t dx, size_t dy);

/* Check two-dimensional detail up close and neutral output at distance or after disabling. */
static bool grain_filter(game_t *game, gpu_quad_t *quad);

/* Compare corresponding world positions, allowing for output quantization. */
static bool grain_matches(const game_t *game, size_t shift);

/* Move the camera an integral number of pixels and rebase at a fractional cell. */
static bool grain_motion(game_t *game, gpu_quad_t *quad);

gpu_status_t gpu_check_grain(game_t *game)
{
    if (!game)
        return GPU_ERR_ARG;
    gpu_quad_t *quad = calloc(1, sizeof(*quad));
    if (!quad)
        return GPU_ERR_ALLOC;
    gpu_status_t status = gpu_quad_init(quad, game, (vec3_t){48, 48, -GRAIN_HEIGHT_M});
    if (status == GPU_OK && !grain_setup(quad))
        status = GPU_ERR_SCENE;
    if (status == GPU_OK && !grain_filter(game, quad)) {
        fprintf(stderr, "grain: missing detail or failed distance filter or reset\n");
        status = GPU_ERR_PICTURE;
    }
    if (status == GPU_OK && !grain_motion(game, quad)) {
        fprintf(stderr, "grain: detail moved with the camera or origin\n");
        status = GPU_ERR_PICTURE;
    }
    mesh_deinit(&quad->mesh);
    free(quad);
    return status;
}

static bool grain_setup(gpu_quad_t *quad)
{
    vec3_t pitch = {-0.5f * MAT_PI, 0, 0};
    scene_t *scene = &quad->scene;
    size_t camera = quad->camera.node.slot;
    scene_point_t origin = {.x = 1e10, .z = -1e10};
    return scene_rebase(scene, origin) == SCENE_OK &&
           scene_set_position(scene, camera, vec_zero()) == SCENE_OK &&
           scene_set_position(scene, quad->surface, vec_zero()) == SCENE_OK &&
           scene_set_euler(scene, camera, pitch) == SCENE_OK &&
           scene_set_euler(scene, quad->surface, pitch) == SCENE_OK;
}

static bool grain_read(game_t *game, gpu_quad_t *quad, scene_grain_t grain, gpu_frame_t *out)
{
    scene_material_t material = {.tint = {1, 1, 1}, .grain = grain};
    if (scene_set_material(&quad->scene, quad->surface, material) != SCENE_OK)
        return false;
    scene_update(&quad->scene);
    render_pass_t pass = {
        .scene = &quad->scene, .camera = &quad->camera,
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {0, -1, 0}, .sun_color = {1, 1, 1}, .sun_intensity = 1,
                .exposure = 0.5f, .tone = RENDER_TONE_NONE}
    };
    return gpu_read_pass(&game->renderer, out, &pass) == GPU_OK;
}

static size_t grain_differences(const gpu_frame_t *a, const gpu_frame_t *b, size_t dx, size_t dy)
{
    size_t count = 0;
    size_t offset = dy * GPU_WIDTH + dx;
    for (size_t y = 0; y + dy < GPU_HEIGHT; ++y) {
        for (size_t x = 0; x + dx < GPU_WIDTH; ++x) {
            size_t i = y * GPU_WIDTH + x;
            if (abs(a->pixels[i][0] - b->pixels[i + offset][0]) > GRAIN_TOLERANCE)
                ++count;
        }
    }
    return count;
}

static bool grain_filter(game_t *game, gpu_quad_t *quad)
{
    gpu_frame_t *plain = &game->baseline;
    gpu_frame_t *image = &game->candidate;
    scene_grain_t off = {0};
    if (!grain_read(game, quad, off, plain) || !grain_read(game, quad, GRAIN_FINE, image))
        return false;
    /* Losing origin precision on one axis produces stripes that can still pass a pan. */
    size_t changed = grain_differences(plain, image, 0, 0);
    size_t across = grain_differences(image, image, GRAIN_SHIFT_PX, 0);
    size_t down = grain_differences(image, image, 0, GRAIN_SHIFT_PX);
    if (across < GRAIN_MIN_CHANGED || down < GRAIN_MIN_CHANGED) {
        fprintf(stderr, "grain: only %zu horizontal and %zu vertical differences\n", across, down);
        return false;
    }
    if (changed < GRAIN_MIN_CHANGED || !grain_read(game, quad, off, image) ||
        memcmp(plain, image, sizeof(*plain)))
        return false;
    size_t camera = quad->camera.node.slot;
    return scene_set_position(&quad->scene, camera, vec_make(0, 40, 0)) == SCENE_OK &&
           grain_read(game, quad, GRAIN_FINE, image) && !memcmp(plain, image, sizeof(*plain));
}

static bool grain_matches(const game_t *game, size_t shift)
{
    return grain_differences(&game->candidate, &game->baseline, shift, 0) == 0;
}

static bool grain_motion(game_t *game, gpu_quad_t *quad)
{
    scene_t *scene = &quad->scene;
    size_t camera = quad->camera.node.slot;
    float height = 2 * GRAIN_HEIGHT_M * tanf(0.5f * quad->camera.cfg.lens.fov_y_rad);
    vec3_t step = {height * (float)GRAIN_SHIFT_PX / (float)GPU_HEIGHT, 0, 0};
    if (scene_set_position(scene, camera, vec_zero()) != SCENE_OK ||
        !grain_read(game, quad, GRAIN_FINE, &game->baseline) ||
        scene_set_position(scene, camera, step) != SCENE_OK ||
        !grain_read(game, quad, GRAIN_FINE, &game->candidate) ||
        !grain_matches(game, GRAIN_SHIFT_PX))
        return false;
    scene_point_t origin = scene->origin;
    origin.x += 0.1875;
    origin.z -= 0.09375;
    return scene_rebase(scene, origin) == SCENE_OK &&
           grain_read(game, quad, GRAIN_FINE, &game->candidate) &&
           grain_matches(game, GRAIN_SHIFT_PX);
}
