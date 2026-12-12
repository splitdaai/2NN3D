/* Owns the fixed camera, sloped receiver, occluder and their GPU resources. */

#include <assert.h>

#include "gpu.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"

static const window_cfg_t GPU_WINDOW = {
    .title = "nn3d renderer checks", .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT
};
static const camera_cfg_t GPU_CAMERA = {
    .lens = { .fov_y_rad = 0.9f, .near_m = 0.1f, .far_m = 50 },
    .chase = { .min_length_m = 1, .terrain_samples = 1 }
};
static const vec3_t GPU_EYE = { 0, 3.8f, 8 };
static const vec3_t GPU_LOOK = { 0, -3.4f, -8 };
static const vec3_t GPU_BLOCK_TINT = { 0.85f, 0.33f, 0.17f };
static const vec3_t GPU_GROUND_TINT = { 0.43f, 0.72f, 0.29f };
static const float GPU_FOG_PER_M = 0.08f;
static const render_env_t GPU_ENV = {
    .clear_color = { 0.16f, 0.36f, 0.67f }, .fog_color = { 0.59f, 0.71f, 0.83f },
    .light_dir = { 1, -0.75f, -0.4f }, .ambient = 0.23f,
    .shadow = { .radius_m = 12, .bias = 0.00005f, .strength = 0.8f }
};

static const char GPU_GRAYSCALE[] =
    "in vec2 v_uv;\n"
    "uniform sampler2D u_scene;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "    vec3 rgb = texture(u_scene, v_uv).rgb;\n"
    "    color = vec4(vec3(dot(rgb, vec3(0.2126, 0.7152, 0.0722))), 1.0);\n"
    "}\n";

/* Loads both fixture meshes and the shared opaque texel into zeroed game handles. */
static gpu_status_t gpu_load_assets(game_t *game);

/* Uploads the named OBJ into an empty handle, releasing CPU vertices after upload. */
static gpu_status_t gpu_load_mesh(mesh_t *out, const char *asset);

/* Builds the fixture roots in a fresh graph. Their transforms remain fixed. */
static gpu_status_t gpu_build_scene(game_t *game);

/* Adds one textured root to the graph, returning its slot for material changes. */
static gpu_status_t gpu_add_surface(game_t *game, size_t *out_node, mesh_t mesh, vec3_t tint);

/* Places a free camera looking at the block from above the near end of the slope. */
static gpu_status_t gpu_place_camera(game_t *game);

gpu_status_t gpu_fixture_init(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    if (window_create(&game->window, GPU_WINDOW) != WINDOW_OK)
        return GPU_ERR_WINDOW;
    int32_t width = 0;
    int32_t height = 0;
    window_drawable_size(game->window, &width, &height);
    if (width < GPU_WIDTH || height < GPU_HEIGHT)
        return GPU_ERR_WINDOW;
    if (render_init(&game->renderer) != RENDER_OK)
        return GPU_ERR_RENDER;
    if (render_post_init(&game->post, GPU_GRAYSCALE) != RENDER_OK)
        return GPU_ERR_RENDER;
    gpu_status_t status = gpu_load_assets(game);
    if (status != GPU_OK)
        return status;
    return gpu_build_scene(game);
}

gpu_status_t gpu_asset_path(char *out, size_t capacity, const char *asset)
{
    if (out == NULL || capacity == 0 || asset == NULL)
        return GPU_ERR_ARG;
    path_status_t status = path_join(out, capacity, host_base_path(), asset);
    return status == PATH_OK ? GPU_OK : GPU_ERR_ASSET;
}

void gpu_fixture_deinit(game_t *game)
{
    if (game == NULL || game->window == NULL)
        return;
    mesh_deinit(&game->block);
    mesh_deinit(&game->ridge);
    texture_deinit(&game->white);
    render_post_deinit(&game->post);
    render_deinit(&game->renderer);
    window_destroy(game->window);
    game->window = NULL;
}

gpu_status_t gpu_capture(game_t *game, gpu_frame_t *out, unsigned effects, unsigned divisor)
{
    if (out == NULL)
        return GPU_ERR_ARG;
    gpu_status_t status = gpu_draw_scene(game, effects, divisor);
    if (status != GPU_OK)
        return status;
    if (render_read_rgba((uint8_t *)out->pixels, GPU_WIDTH / (int32_t)divisor,
                         GPU_HEIGHT / (int32_t)divisor) != RENDER_OK)
        return GPU_ERR_RENDER;
    return GPU_OK;
}

gpu_status_t gpu_draw_scene(game_t *game, unsigned effects, unsigned divisor)
{
    if (game == NULL || (divisor != 1 && divisor != GPU_HALF_SIZE_DIVISOR))
        return GPU_ERR_ARG;
    scene_material_t ground = {
        .tint = GPU_GROUND_TINT, .fog_per_m = (effects & GPU_FOG) ? GPU_FOG_PER_M : 0
    };
    size_t ground_node = NN_NONE;
    if (scene_resolve_ref(&game->scene, &ground_node, game->ground) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_material(&game->scene, ground_node, ground) != SCENE_OK)
        return GPU_ERR_SCENE;
    render_pass_t pass = {
        .scene = &game->scene, .camera = &game->camera, .env = GPU_ENV,
        .measure_gpu = (effects & GPU_TIMER) != 0,
        .post = (effects & GPU_POST) ? &game->post : NULL,
        .width_px = GPU_WIDTH / (int32_t)divisor, .height_px = GPU_HEIGHT / (int32_t)divisor
    };
    if (!(effects & GPU_SHADOW))
        pass.env.shadow.strength = 0;
    pass.env.shadow.filtered = (effects & GPU_FILTER) != 0;
    if (render_draw(&game->renderer, &pass) != RENDER_OK)
        return GPU_ERR_RENDER;
    return GPU_OK;
}

static gpu_status_t gpu_load_assets(game_t *game)
{
    assert(game != NULL);
    char path[PATH_BYTES] = {0};
    gpu_status_t status = gpu_asset_path(path, sizeof(path), "assets/white.ppm");
    if (status != GPU_OK)
        return status;
    if (texture_load_2d(&game->white, path) != TEXTURE_OK)
        return GPU_ERR_ASSET;
    status = gpu_load_mesh(&game->ridge, "assets/ridge.obj");
    if (status != GPU_OK)
        return status;
    return gpu_load_mesh(&game->block, "assets/block.obj");
}

static gpu_status_t gpu_load_mesh(mesh_t *out, const char *asset)
{
    assert(out != NULL && asset != NULL);
    char path[PATH_BYTES] = {0};
    gpu_status_t resolved = gpu_asset_path(path, sizeof(path), asset);
    if (resolved != GPU_OK)
        return resolved;
    mesh_cpu_t cpu = {0};
    if (mesh_cpu_parse_obj(&cpu, path) != MESH_OK)
        return GPU_ERR_ASSET;
    mesh_status_t status = mesh_upload(out, &cpu);
    mesh_cpu_deinit(&cpu);
    return status == MESH_OK ? GPU_OK : GPU_ERR_ASSET;
}

static gpu_status_t gpu_build_scene(game_t *game)
{
    assert(game != NULL);
    if (scene_init(&game->scene) != SCENE_OK)
        return GPU_ERR_SCENE;
    size_t ground = NN_NONE;
    gpu_status_t status = gpu_add_surface(game, &ground, game->ridge, GPU_GROUND_TINT);
    if (status != GPU_OK)
        return status;
    if (scene_capture_ref(&game->scene, &game->ground, ground) != SCENE_OK)
        return GPU_ERR_SCENE;
    size_t block = NN_NONE;
    status = gpu_add_surface(game, &block, game->block, GPU_BLOCK_TINT);
    if (status != GPU_OK)
        return status;
    status = gpu_place_camera(game);
    if (status != GPU_OK)
        return status;
    scene_update(&game->scene);
    return GPU_OK;
}

static gpu_status_t gpu_add_surface(game_t *game, size_t *out_node, mesh_t mesh, vec3_t tint)
{
    assert(game != NULL && out_node != NULL);
    if (scene_add(&game->scene, out_node, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_drawable(&game->scene, *out_node, mesh, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_material_t material = { .tint = tint };
    if (scene_set_material(&game->scene, *out_node, material) != SCENE_OK)
        return GPU_ERR_SCENE;
    return GPU_OK;
}

static gpu_status_t gpu_place_camera(game_t *game)
{
    assert(game != NULL);
    size_t node = NN_NONE;
    if (camera_init(&game->camera, GPU_CAMERA) != CAMERA_OK)
        return GPU_ERR_SCENE;
    if (scene_add(&game->scene, &node, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_capture_ref(&game->scene, &game->camera.node, node) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_position(&game->scene, node, GPU_EYE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_euler(&game->scene, node, camera_euler_from_forward(GPU_LOOK)) != SCENE_OK)
        return GPU_ERR_SCENE;
    return GPU_OK;
}
