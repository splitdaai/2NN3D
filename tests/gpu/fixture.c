/* Owns the fixed camera, sloped receiver, occluder and their GPU resources. */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/color.h"
#include "nn3d/gltf_gpu.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"

enum { GPU_TILE_PX = 512, GPU_SHADER_FRAME_LIMIT = 512 };
static const float GPU_SHADOW_DISTANCE_M = 30;
static const float GPU_CASTER_HEIGHT_M = 200;
static const float GPU_SPLIT_BLEND = 0.5f;
static const window_cfg_t GPU_WINDOW = {
    .title = "nn3d renderer checks", .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT
};
static const camera_cfg_t GPU_CAMERA = {
    .lens = { .fov_y_rad = 0.9f, .near_m = 0.1f, .far_m = 50 },
    .chase = { .min_length_m = 1, .terrain_samples = 1 }
};
static const vec3_t GPU_EYE = { 0, 3.8f, 8 };
static const vec3_t GPU_LOOK = { 0, -3.4f, -8 };
static const vec3_t GPU_GROUND_TINT = { 0.43f, 0.72f, 0.29f };
static const float GPU_GROUND_METALLIC = 0.5f;
static const float GPU_GROUND_ROUGHNESS = 0.65f;
static const float GPU_FOG_PER_M = 0.08f;
/* Force the local program while the light misses both receiver bounds. */
static const light_t GPU_DISTANT_POINT = {
    .position = {0, 1000, 0}, .color = {1, 1, 1}, .intensity = 1, .range_m = 1
};
static const render_env_t GPU_ENV = {
    .clear_color = { 0.16f, 0.36f, 0.67f }, .fog_color = { 0.59f, 0.71f, 0.83f },
    .light_dir = { 1, -0.75f, -0.4f }, .ambient = 0.23f,
    .sun_color = {.x = 1, .y = 1, .z = 1}, .sky_intensity = 1,
    .exposure = 1, .tone = RENDER_TONE_NONE,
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

static const char GPU_SHADER_VERTEX[] =
    "out vec2 v_uv;\n"
    "void main() { v_uv = vec2(0.0); gl_Position = vec4(1.0); }\n";

typedef struct {
    const char *fragment;
    shader_status_t expected;
} gpu_shader_case_t;

/* Reuse the same job for a good link immediately after each failure. */
static const gpu_shader_case_t GPU_SHADER_CASES[] = {
    {.fragment = "out vec4 color; void main() { color = ; }", .expected = SHADER_ERR_COMPILE},
    {.fragment = GPU_GRAYSCALE, .expected = SHADER_OK},
    {.fragment = "in vec3 v_uv; out vec4 color; void main() { color = vec4(v_uv, 1.0); }",
     .expected = SHADER_ERR_LINK},
    {.fragment = GPU_GRAYSCALE, .expected = SHADER_OK}
};
enum { GPU_SHADER_CASE_COUNT = sizeof(GPU_SHADER_CASES) / sizeof(GPU_SHADER_CASES[0]) };

/* Advance one synchronous/deferred pair on the borrowed fixture. Reject unexpected results. */
static gpu_status_t gpu_check_shader_case(game_t *game);

/* Check all handles before releasing any linked output. The caller retains the borrowed post. */
static gpu_status_t gpu_check_shader_result(render_post_t *post, shader_status_t status,
                                            shader_status_t expected);

/* Verify occupied storage, cancellation and reuse on a live fixture. */
static gpu_status_t gpu_start_post_job(game_t *game);

/* Loads the textured GLB occluder beside the OBJ receiver. */
static gpu_status_t gpu_load_assets(game_t *game);

/* Uploads the named OBJ into an empty handle, releasing CPU vertices after upload. */
static gpu_status_t gpu_load_mesh(mesh_t *out, const char *asset);

/* Builds the fixture roots in a fresh graph. Their transforms remain fixed. */
static gpu_status_t gpu_build_scene(game_t *game);

/* Adds the receiver and records its slot for material changes. */
static gpu_status_t gpu_add_ground(game_t *game);

/* Choose the receiver shading and fog for the requested switch combination. */
static scene_material_t gpu_ground_material(unsigned effects);

/* Places a free camera looking at the block from above the near end of the slope. */
static gpu_status_t gpu_place_camera(game_t *game);

gpu_status_t gpu_scene_init(scene_t *scene, camera_t *camera, const game_t *game)
{
    if (!scene || !camera || !game)
        return GPU_ERR_ARG;
    *camera = game->camera;
    size_t eye = NN_NONE;
    if (scene_init(scene) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_add(scene, &eye, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_capture_ref(scene, &camera->node, eye) != SCENE_OK)
        return GPU_ERR_SCENE;
    return GPU_OK;
}

gpu_status_t gpu_quad_init(gpu_quad_t *quad, const game_t *game, vec3_t shape)
{
    if (!quad || !game)
        return GPU_ERR_ARG;
    gpu_status_t status = gpu_quad_upload(&quad->mesh, shape, false, false);
    if (status != GPU_OK)
        return status;
    scene_t *scene = &quad->scene;
    status = gpu_scene_init(scene, &quad->camera, game);
    if (status != GPU_OK)
        return status;
    if (scene_add(scene, &quad->surface, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_drawable(scene, quad->surface, quad->mesh, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_update(scene);
    return GPU_OK;
}

gpu_status_t gpu_quad_upload(mesh_t *out, vec3_t shape, bool mirror_u, bool reverse)
{
    if (!out || !(shape.x > 0 && shape.y > 0 && shape.z < 0))
        return GPU_ERR_ARG;
    float left = mirror_u ? 1 : 0;
    float right = 1 - left;
    mesh_vertex_t vertices[] = {
        {.px = -shape.x, .py = -shape.y, .pz = shape.z, .nz = 1, .u = left},
        {.px =  shape.x, .py = -shape.y, .pz = shape.z, .nz = 1, .u = right},
        {.px =  shape.x, .py =  shape.y, .pz = shape.z, .nz = 1, .u = right, .v = 1},
        {.px = -shape.x, .py =  shape.y, .pz = shape.z, .nz = 1, .u = left, .v = 1}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    uint32_t reversed[] = {0, 2, 1, 0, 3, 2};
    mesh_cpu_t cpu = {
        .vertices = vertices, .vertex_count = sizeof(vertices) / sizeof(vertices[0]),
        .indices = reverse ? reversed : indices,
        .index_count = sizeof(indices) / sizeof(indices[0])
    };
    if (mesh_cpu_tangents(&cpu) != MESH_OK)
        return GPU_ERR_ASSET;
    mesh_status_t status = mesh_upload(out, &cpu);
    return status == MESH_OK ? GPU_OK : GPU_ERR_ASSET;
}

gpu_status_t gpu_check_post_job(game_t *game)
{
    if (!game || game->shader_checked)
        return GPU_ERR_ARG;
    if (game->shader_frames >= GPU_SHADER_FRAME_LIMIT)
        return GPU_ERR_RUN;
    game->shader_frames++;
    if (game->shader_case < GPU_SHADER_CASE_COUNT)
        return gpu_check_shader_case(game);
    if (!game->queued_post.pending.program)
        return gpu_start_post_job(game);

    render_post_t *queued = &game->queued_post;
    render_status_t status = render_post_poll(queued);
    if (status == RENDER_PENDING)
        return render_post_is_live(queued) ? GPU_ERR_RENDER : GPU_OK;
    if (!render_device_is_ok())
        return GPU_ERR_RENDER;
    if (status != RENDER_OK || !render_post_is_live(queued) || queued->pending.program)
        return GPU_ERR_RENDER;
    render_post_deinit(&game->post);
    game->post = *queued;
    *queued = (render_post_t){0};
    if (gpu_capture(game, &game->candidate, GPU_POST, 1) != GPU_OK)
        return GPU_ERR_RENDER;
    if (memcmp(&game->baseline, &game->candidate, sizeof(game->candidate)) != 0)
        return GPU_ERR_PICTURE;
    game->shader_checked = true;
    printf("PASS submitted effect matched the synchronous image in %zu callbacks\n",
           game->shader_frames);
    return GPU_OK;
}

gpu_status_t gpu_fixture_init(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    game->cascade_count = SHADOW_MAX_CASCADES;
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
    gltf_gpu_destroy(game->block_gpu);
    gltf_asset_destroy(game->block);
    mesh_deinit(&game->ridge);
    texture_deinit(&game->white);
    render_post_deinit(&game->post);
    render_post_deinit(&game->queued_post);
    render_deinit(&game->renderer);
    window_destroy(game->window);
    game->window = NULL;
}

shadow_cfg_t gpu_copy_shadow(void)
{
    return GPU_ENV.shadow;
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

gpu_status_t gpu_read_pass(renderer_t *renderer, gpu_frame_t *out, const render_pass_t *pass)
{
    if (renderer == NULL || out == NULL || pass == NULL)
        return GPU_ERR_ARG;
    if (pass->width_px > GPU_WIDTH || pass->height_px > GPU_HEIGHT)
        return GPU_ERR_ARG;
    render_status_t status = render_draw(renderer, pass);
    if (status != RENDER_OK)
        return GPU_ERR_RENDER;
    status = render_read_rgba(out->pixels[0], pass->width_px, pass->height_px);
    bool clean = render_device_is_ok();
    return status == RENDER_OK && clean ? GPU_OK : GPU_ERR_RENDER;
}

size_t gpu_count_msaa_objects(render_msaa_t target)
{
    size_t color = render_device_count_objects(0, target.framebuffer, target.color);
    return color + render_device_count_objects(0, 0, target.depth);
}

gpu_status_t gpu_draw_scene(game_t *game, unsigned effects, unsigned divisor)
{
    if (game == NULL || (divisor != 1 && divisor != GPU_HALF_SIZE_DIVISOR))
        return GPU_ERR_ARG;
    scene_material_t ground = gpu_ground_material(effects);
    size_t ground_node = NN_NONE;
    if (scene_resolve_ref(&game->scene, &ground_node, game->ground) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_material(&game->scene, ground_node, ground) != SCENE_OK)
        return GPU_ERR_SCENE;
    render_pass_t pass = {
        .scene = &game->scene, .camera = &game->camera, .env = GPU_ENV,
        .samples = (effects & GPU_MSAA) ? RENDER_MSAA_4X : 0,
        .fxaa = (effects & GPU_FXAA) != 0,
        .measure_gpu = (effects & GPU_TIMER) != 0,
        .measure_stages = (effects & GPU_STAGE_TIMES) != 0,
        .post = (effects & GPU_POST) ? &game->post : NULL,
        .width_px = GPU_WIDTH / (int32_t)divisor, .height_px = GPU_HEIGHT / (int32_t)divisor
    };
    pass.env.clear_color = color_linear_rgb(GPU_ENV.clear_color);
    pass.env.fog_color = color_linear_rgb(GPU_ENV.fog_color);
    pass.env.ambient = color_srgb_to_linear(GPU_ENV.ambient);
    pass.env.sun_intensity = 1 - pass.env.ambient;
    if (effects & GPU_CASCADES) {
        pass.env.shadow.cascades = game->cascade_count;
        pass.env.shadow.size_px = (effects & GPU_DEFAULT_TILE) ? 0 : GPU_TILE_PX;
        pass.env.shadow.distance_m = GPU_SHADOW_DISTANCE_M;
        pass.env.shadow.split_blend = GPU_SPLIT_BLEND;
        pass.env.shadow.debug_cascades = (effects & GPU_CASCADE_TINT) != 0;
    }
    if (!(effects & GPU_SHADOW))
        pass.env.shadow.strength = 0;
    pass.env.shadow.filtered = (effects & GPU_FILTER) != 0;
    if (effects & GPU_REMOTE_LIGHT)
        pass.local_lights = (light_list_t){.lights = &GPU_DISTANT_POINT, .count = 1};
    if (render_draw(&game->renderer, &pass) != RENDER_OK)
        return GPU_ERR_RENDER;
    return GPU_OK;
}

gpu_status_t gpu_raise_block(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    size_t ground = NN_NONE;
    scene_t *scene = &game->scene;
    scene_status_t status = scene_resolve_ref(scene, &ground, game->ground);
    if (status != SCENE_OK)
        return GPU_ERR_SCENE;
    vec3_t shift = vec_scale(vec_normalize(GPU_ENV.light_dir), -GPU_CASTER_HEIGHT_M);
    /* The block is the only drawable besides the ridge. Keep its projected footprint. */
    for (size_t i = 0; i < scene->count; i++) {
        scene_node_t *node = &scene->nodes[i];
        if (i == ground || !node->occupied || !mesh_is_live(node->mesh))
            continue;
        node->world = mat_mul(mat_translate(shift), node->world);
        return GPU_OK;
    }
    return GPU_ERR_SCENE;
}

static gpu_status_t gpu_load_assets(game_t *game)
{
    assert(game != NULL);
    char path[PATH_BYTES] = {0};
    gpu_status_t status = gpu_asset_path(path, sizeof(path), GPU_WHITE_IMAGE);
    if (status != GPU_OK)
        return status;
    texture_status_t load = texture_load_2d(&game->white, path, TEXTURE_SRGB);
    if (load != TEXTURE_OK)
        return GPU_ERR_ASSET;
    status = gpu_load_mesh(&game->ridge, "assets/ridge.obj");
    if (status != GPU_OK)
        return status;
    status = gpu_asset_path(path, sizeof(path), "assets/block.glb");
    if (status != GPU_OK)
        return status;
    if (gltf_asset_create(&game->block, path) != GLTF_OK)
        return GPU_ERR_ASSET;
    if (gltf_gpu_create(&game->block_gpu, game->block) != GLTF_OK)
        return GPU_ERR_ASSET;
    return GPU_OK;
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
    gpu_status_t status = gpu_add_ground(game);
    if (status != GPU_OK)
        return status;
    size_t block = game->scene.count;
    size_t needed = 0;
    gltf_placement_t place = { .parent = NN_NONE, .gpu = game->block_gpu };
    if (gltf_scene_add(&game->scene, &needed, game->block, place) != GLTF_OK)
        return GPU_ERR_SCENE;
    /* Keep the switch tests on their original Lambert reference. GGX has its own fixture. */
    if (needed != 1 || game->scene.count != block + 1)
        return GPU_ERR_SCENE;
    scene_material_t material = game->scene.nodes[block].material;
    material.ggx = false;
    if (scene_set_material(&game->scene, block, material) != SCENE_OK)
        return GPU_ERR_SCENE;
    game->block_mesh = game->scene.nodes[block].mesh;
    if (!mesh_is_live(game->block_mesh))
        return GPU_ERR_SCENE;
    status = gpu_place_camera(game);
    if (status != GPU_OK)
        return status;
    scene_update(&game->scene);
    return GPU_OK;
}

static gpu_status_t gpu_add_ground(game_t *game)
{
    assert(game != NULL);
    size_t ground = NN_NONE;
    if (scene_add(&game->scene, &ground, NN_NONE) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_set_drawable(&game->scene, ground, game->ridge, game->white) != SCENE_OK)
        return GPU_ERR_SCENE;
    scene_material_t material = gpu_ground_material(GPU_OFF);
    if (scene_set_material(&game->scene, ground, material) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (scene_capture_ref(&game->scene, &game->ground, ground) != SCENE_OK)
        return GPU_ERR_SCENE;
    return GPU_OK;
}

static scene_material_t gpu_ground_material(unsigned effects)
{
    scene_material_t ground = {
        .tint = color_linear_rgb(GPU_GROUND_TINT),
        .fog_per_m = (effects & GPU_FOG) ? GPU_FOG_PER_M : 0
    };
    if (effects & GPU_GGX_GROUND) {
        ground.ggx = true;
        ground.metallic = GPU_GROUND_METALLIC;
        ground.roughness = GPU_GROUND_ROUGHNESS;
    }
    return ground;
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

static gpu_status_t gpu_check_shader_case(game_t *game)
{
    assert(game);
    assert(game->shader_case < GPU_SHADER_CASE_COUNT);
    const gpu_shader_case_t *test = &GPU_SHADER_CASES[game->shader_case];
    render_post_t *queued = &game->queued_post;
    shader_job_t *job = &queued->pending;
    shader_t *out = &queued->shader;
    if (!job->program) {
        shader_status_t built = shader_build(out, GPU_SHADER_VERTEX, test->fragment);
        gpu_status_t check = gpu_check_shader_result(queued, built, test->expected);
        if (check != GPU_OK)
            return check;
        shader_status_t submitted = shader_job_submit(job, GPU_SHADER_VERTEX, test->fragment);
        return submitted == SHADER_OK && job->program ? GPU_OK : GPU_ERR_RENDER;
    }
    shader_status_t status = shader_job_poll(job, out);
    if (status == SHADER_PENDING)
        return job->program && !out->program ? GPU_OK : GPU_ERR_RENDER;
    gpu_status_t check = gpu_check_shader_result(queued, status, test->expected);
    if (check != GPU_OK)
        return check;
    ++game->shader_case;
    return GPU_OK;
}

static gpu_status_t gpu_check_shader_result(render_post_t *post, shader_status_t status,
                                            shader_status_t expected)
{
    assert(post);
    assert(expected != SHADER_PENDING);
    const shader_job_t *job = &post->pending;
    bool empty = !job->program && !job->vertex && !job->fragment && !job->parallel;
    bool live = post->shader.program != 0;
    bool clean = render_device_is_ok();
    if (status != expected || !empty || live != (expected == SHADER_OK) || !clean) {
        fprintf(stderr, "FAIL shader status %d, expected %d, job empty %d, output %d, GL %d\n",
                status, expected, empty, live, clean);
        return GPU_ERR_RENDER;
    }
    shader_deinit(&post->shader);
    return GPU_OK;
}

static gpu_status_t gpu_start_post_job(game_t *game)
{
    assert(game && render_post_is_live(&game->post));
    assert(game->shader_case == GPU_SHADER_CASE_COUNT);
    render_post_t *queued = &game->queued_post;
    if (render_post_submit(&game->post, GPU_GRAYSCALE) != RENDER_ERR_ARG ||
        render_post_submit(queued, GPU_GRAYSCALE) != RENDER_OK ||
        render_post_submit(queued, GPU_GRAYSCALE) != RENDER_ERR_ARG)
        return GPU_ERR_RENDER;
    render_post_deinit(queued);
    if (render_post_poll(queued) != RENDER_ERR_ARG || render_post_is_live(queued))
        return GPU_ERR_RENDER;
    if (render_post_submit(queued, GPU_GRAYSCALE) != RENDER_OK ||
        render_post_is_live(queued))
        return GPU_ERR_RENDER;
    if (shader_job_poll(&queued->pending, &game->post.shader) != SHADER_ERR_ARG)
        return GPU_ERR_RENDER;
    printf("Shader completion query %s\n", queued->pending.parallel ? "enabled" : "unavailable");
    return gpu_capture(game, &game->baseline, GPU_POST, 1);
}
