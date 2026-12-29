/* Full-renderer replay. Native usage: orbit_drive drive.orb empty-output-directory */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "nn3d/color.h"
#include "nn3d/game.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d/window.h"

enum {
    WIDTH = 960, HEIGHT = 540, TILE = 512, FACE = 128, FRAMES = 640, WARMUP = 48,
    MAX_MESHES = 56, MAX_VERTICES = 1000000, MAX_INDICES = 3000000,
    RGB = 3, RGBA = 4, VERTEX_FLOATS = 6, FRAME_FLOATS = 11
};

typedef struct {
    uint64_t cpu_ns, elapsed_ns, draws, triangles;
} timing_t;

typedef struct {
    fpos_t payload;
    size_t vertices, indices;
    bool moving;
    vec3_t tint;
    float roughness, metallic;
} drive_part_t;

struct game {
    window_t *window;
    renderer_t renderer;
    scene_t scene;
    camera_t camera;
    size_t eye, truck, next;
    texture_t white, grit;
    skybox_t probe;
    mesh_t meshes[MAX_MESHES];
#ifdef NN3D_DRIVE_TINTS
    render_parts_t assemblies[MAX_MESHES];
#endif
    float frames[FRAMES][FRAME_FLOATS];
    timing_t times[FRAMES];
    const char *directory;
    bool stream;
};

static const window_cfg_t WINDOW = {.title = "Orbit", .width_px = WIDTH, .height_px = HEIGHT};
static const camera_cfg_t CAMERA = {
    .lens = {.fov_y_rad = 1, .near_m = 0.18f, .far_m = 1200},
    .chase = {.min_length_m = 1, .terrain_samples = 1}
};
static const daylight_t SKY = {
    .colors = {
        .zenith = {0.025f, 0.105f, 0.29f}, .horizon = {0.215f, 0.355f, 0.57f},
        .ground = {0.32f, 0.21f, 0.14f}, .sun = {1, 0.89f, 0.73f},
        .intensity = 1.75f, .falloff_per_m = 0.008f
    },
    .direction = {-0.6f, 0.64f, 0.48f}
};
static const render_env_t ENV = {
    .sky_intensity = 1, .exposure = 1, .tone = RENDER_TONE_ACES, .reflection_strength = 0.83f,
    .shadow = {.strength = 0.86f, .filtered = true, .cascades = 2, .size_px = 1024,
               .distance_m = 95, .split_blend = 0.83f, .bias = 0.00008f}
};
static const size_t CAPTURES[] = {0, 61, 137, 240, 480};

/* Approximate low sandstone ridges, warm sand and sunlit clouds for the static probe. */
static vec3_t drive_horizon(vec3_t ray);

/* Write one face of the local reflection environment, in cubemap axis order. */
static bool drive_face(const char *path, size_t face);

/* Load the six generated PPM files once outside the timed replay, then remove them. */
static bool drive_probe(skybox_t *probe, const char *directory);

/* Generate a repeatable sample on one octave of the seamless grit tile. */
static float drive_grain(unsigned x, unsigned y, unsigned mask);

/* Blend coarse mineral streaks with fine grains in a reusable, mipmapped surface map. */
static bool drive_grit(texture_t *texture);

/* Read a bounded array of finite ORB1 numbers. */
static bool drive_numbers(FILE *src, float *out, size_t count);

/* Decode indexed triangles and check every index before upload. */
static bool drive_geometry(FILE *src, mesh_cpu_t *cpu);

/* Index one bounded part and advance to the next record without retaining any geometry. */
static bool drive_part(FILE *src, drive_part_t *part);

/* Borrow an ordinary mesh or a multi-colour assembly under the correct transform. */
static bool drive_place(game_t *game, mesh_t mesh, const drive_part_t *part);

/* Load one contiguous range, staging at most one mesh at a time. */
static bool drive_meshes(game_t *game, FILE *src, size_t count);

#ifdef NN3D_DRIVE_TINTS
/* Count the longest run with the same pose, texture and surface response. */
static size_t drive_run(const drive_part_t *parts, size_t count);

/* Assemble a run in source order. Leave partial storage owned by the game on error. */
static bool drive_assemble(render_parts_t *owner, FILE *src, const drive_part_t *parts,
                           size_t count);
#endif

/* Accept only the local little-endian ORB1 layout and a complete drive. */
static bool drive_load(game_t *game, FILE *src);

/* Position the vehicle and camera and invoke the full engine renderer. */
static bool drive_render(game_t *game, size_t frame);

/* Rerender one untimed checkpoint, writing upright RGB rows. */
static bool drive_capture(game_t *game, size_t frame, uint8_t *rgba);

/* Repeat the route outside the timed interval and pipe raw RGBA frames to the verifier. */
static bool drive_stream(game_t *game, uint8_t *pixels);

/* Write the timings once the entire run and all screenshots have succeeded. */
static bool drive_report(const game_t *game);

/* Time the update and draw, then synchronize on a single back-buffer pixel. */
static bool drive_sample(game_t *game, size_t frame);

static vec3_t drive_horizon(vec3_t ray)
{
    float a = atan2f(ray.x, ray.z);
    if (ray.y < -0.1f) {
        float sand = 0.77f + 0.22f * sinf(16 * ray.y + 2 * sinf(3 * a));
        float dune = 0.11f * cosf(11 * a + 8 * ray.y);
        return vec_scale(vec_make(0.57f, 0.39f, 0.29f), sand + dune);
    }
    float ridge = 0.14f + 0.09f * sinf(5 * a) + 0.08f * sinf(13 * a) + 0.03f * sinf(27 * a);
    if (ray.y < ridge) {
        float band = 0.66f + 0.23f * sinf(17 * a) + 0.10f * sinf(78 * ray.y + a);
        return vec_scale(vec_make(0.46f, 0.21f, 0.13f), band);
    }
    float haze = 1 - ray.y;
    float cloud = sinf(12 * ray.x + 8 * ray.y) + sinf(24 * ray.y - 7 * ray.z);
    float light = 0.35f * fmaxf(0, cloud) + 0.2f * haze;
    return vec_make(0.39f * haze + light, 0.36f + light, 0.80f + light);
}

static bool drive_face(const char *path, size_t face)
{
    FILE *file = fopen(path, "wbx");
    if (!file)
        return false;
    bool ok = fprintf(file, "P6\n%d %d\n255\n", FACE, FACE) > 0;
    for (int y = 0; y < FACE && ok; ++y) {
        uint8_t row[FACE * RGB];
        for (int x = 0; x < FACE; ++x) {
            /* The texture decoder inverts the file's row order on upload. */
            float u = (2 * (float)x + 1) / (float)FACE - 1;
            float v = (2 * (float)y + 1) / (float)FACE - 1;
            vec3_t rays[] = {
                {1, v, -u}, {-1, v, u}, {u, 1, -v}, {u, -1, v}, {u, v, 1}, {-u, v, -1}
            };
            vec3_t rgb = drive_horizon(vec_normalize(rays[face]));
            row[x * RGB] = (uint8_t)(255 * color_linear_to_srgb(rgb.x));
            row[x * RGB + 1] = (uint8_t)(255 * color_linear_to_srgb(rgb.y));
            row[x * RGB + 2] = (uint8_t)(255 * color_linear_to_srgb(rgb.z));
        }
        ok = fwrite(row, 1, sizeof(row), file) == sizeof(row);
    }
    if (fclose(file) == 0 && ok)
        return true;
    remove(path);
    return false;
}

static bool drive_probe(skybox_t *probe, const char *directory)
{
    char paths[TEXTURE_CUBE_FACES][PATH_BYTES];
    const char *files[TEXTURE_CUBE_FACES];
    size_t count = 0;
    for (; count < TEXTURE_CUBE_FACES; ++count) {
        char name[32];
        snprintf(name, sizeof(name), "drive-probe-%zu.ppm", count);
        if (path_join(paths[count], PATH_BYTES, directory, name) != PATH_OK ||
            !drive_face(paths[count], count))
            break;
        files[count] = paths[count];
    }
    bool ok = count == TEXTURE_CUBE_FACES && skybox_load(probe, files) == SKYBOX_OK;
    while (count > 0) {
        if (remove(files[--count]) != 0)
            ok = false;
    }
    return ok;
}

static float drive_grain(unsigned x, unsigned y, unsigned mask)
{
    uint32_t n = (x & mask) + TILE * (y & mask);
    n ^= n >> 13;
    n *= 0x85ebca6bu;
    n ^= n >> 16;
    n *= 0xc2b2ae35u;
    return (float)(n >> 24) / 255 - 0.5f;
}

static bool drive_grit(texture_t *texture)
{
    uint8_t *pixels = malloc(TILE * TILE * RGBA);
    if (!pixels)
        return false;
    for (unsigned y = 0; y < TILE; ++y) {
        for (unsigned x = 0; x < TILE; ++x) {
            float value = 0;
            for (unsigned step = 1; step <= 128; step *= 2) {
                unsigned a = x / step, b = y / step, mask = TILE / step - 1;
                float u = (float)(x % step) / (float)step;
                float v = (float)(y % step) / (float)step;
                float lo = (1 - u) * drive_grain(a, b, mask) + u * drive_grain(a + 1, b, mask);
                float hi = (1 - u) * drive_grain(a, b + 1, mask);
                hi += u * drive_grain(a + 1, b + 1, mask);
                value += (1 - v) * lo + v * hi;
            }
            uint8_t *p = pixels + (y * TILE + x) * RGBA;
            p[0] = p[1] = p[2] = (uint8_t)fminf(255, 184 + 39 * value);
            p[3] = 255;
        }
    }
    texture_rgba8_t image = {pixels, TILE * TILE * RGBA, TILE, TILE};
    bool ok = texture_upload_rgba(texture, image, TEXTURE_SRGB) == TEXTURE_OK;
    free(pixels);
    return ok;
}

static bool drive_numbers(FILE *src, float *out, size_t count)
{
    if (fread(out, sizeof(*out), count, src) != count)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(out[i]))
            return false;
    }
    return true;
}

static bool drive_geometry(FILE *src, mesh_cpu_t *cpu)
{
    cpu->vertices = calloc(cpu->vertex_count, sizeof(*cpu->vertices));
    cpu->indices = calloc(cpu->index_count, sizeof(*cpu->indices));
    if (!cpu->vertices || !cpu->indices)
        return false;
    for (size_t i = 0; i < cpu->vertex_count; ++i) {
        float v[VERTEX_FLOATS];
        if (!drive_numbers(src, v, VERTEX_FLOATS))
            return false;
        cpu->vertices[i] = (mesh_vertex_t){
            .px = v[0], .py = v[1], .pz = v[2], .nx = v[3], .ny = v[4], .nz = v[5],
            .u = (v[0] + 0.31f * v[1]) / 14, .v = (v[2] + 1.27f * v[1]) / 14
        };
    }
    if (fread(cpu->indices, sizeof(*cpu->indices), cpu->index_count, src) != cpu->index_count)
        return false;
    for (size_t i = 0; i < cpu->index_count; ++i) {
        if (cpu->indices[i] >= cpu->vertex_count)
            return false;
    }
    return true;
}

static bool drive_part(FILE *src, drive_part_t *part)
{
    uint32_t meta[3];
    float surface[5];
    if (fread(meta, sizeof(*meta), 3, src) != 3 || !drive_numbers(src, surface, 5))
        return false;
    if (meta[0] > 1 || !meta[1] || meta[1] > MAX_VERTICES ||
        !meta[2] || meta[2] > MAX_INDICES || meta[2] % MESH_TRIANGLE_CORNERS)
        return false;
    part->moving = meta[0] != 0;
    part->vertices = meta[1];
    part->indices = meta[2];
    part->tint = color_linear_rgb(vec_make(surface[0], surface[1], surface[2]));
    part->roughness = surface[3];
    part->metallic = surface[4];
    size_t bytes = part->vertices * VERTEX_FLOATS * sizeof(float) +
                   part->indices * sizeof(uint32_t);
    return fgetpos(src, &part->payload) == 0 && fseek(src, (long)bytes, SEEK_CUR) == 0;
}

static bool drive_place(game_t *game, mesh_t mesh, const drive_part_t *part)
{
    scene_material_t material = scene_material_default();
    material.tint = part->tint;
    material.ggx = true;
    material.roughness = part->roughness;
    material.metallic = part->metallic;
    material.fog_per_m = 0.00084f;
    size_t node = NN_NONE, parent = part->moving ? game->truck : NN_NONE;
    texture_t texture = part->moving ? game->white : game->grit;
    return scene_add(&game->scene, &node, parent) == SCENE_OK &&
           scene_set_drawable(&game->scene, node, mesh, texture) == SCENE_OK &&
           scene_set_material(&game->scene, node, material) == SCENE_OK;
}

static bool drive_meshes(game_t *game, FILE *src, size_t count)
{
    drive_part_t parts[MAX_MESHES];
    for (size_t i = 0; i < count; i++) {
        if (!drive_part(src, &parts[i]))
            return false;
    }
    for (size_t i = 0; i < count;) {
        drive_part_t *part = &parts[i];
#ifdef NN3D_DRIVE_TINTS
        size_t run = drive_run(part, count - i);
        if (run > 1) {
            render_parts_t *owner = &game->assemblies[i];
            mesh_t mesh = mesh_empty();
            if (!drive_assemble(owner, src, part, run) ||
                render_parts_drawable(owner, &mesh) != RENDER_OK)
                return false;
            part->tint = vec_make(1, 1, 1);
            if (!drive_place(game, mesh, part))
                return false;
            i += run;
            continue;
        }
#endif
        mesh_cpu_t cpu = {.vertex_count = part->vertices, .index_count = part->indices};
        mesh_t *mesh = &game->meshes[i++];
        bool ok = fsetpos(src, &part->payload) == 0 && drive_geometry(src, &cpu) &&
                  mesh_upload(mesh, &cpu) == MESH_OK;
        mesh_cpu_deinit(&cpu);
        if (!ok || !drive_place(game, *mesh, part))
            return false;
    }
    return true;
}

#ifdef NN3D_DRIVE_TINTS
static size_t drive_run(const drive_part_t *parts, size_t count)
{
    size_t n = 1;
    while (n < count && parts[n].moving == parts->moving &&
           parts[n].roughness == parts->roughness && parts[n].metallic == parts->metallic)
        n++;
    return n;
}

static bool drive_assemble(render_parts_t *owner, FILE *src, const drive_part_t *parts,
                           size_t count)
{
    size_t vertices = 0, indices = 0;
    for (size_t i = 0; i < count; ++i) {
        vertices += parts[i].vertices;
        indices += parts[i].indices;
    }
    if (render_parts_init(owner, vertices, indices) != RENDER_OK)
        return false;
    for (size_t i = 0; i < count; ++i) {
        const drive_part_t *p = &parts[i];
        mesh_cpu_t cpu = {.vertex_count = p->vertices, .index_count = p->indices};
        bool ok = fsetpos(src, &p->payload) == 0 && drive_geometry(src, &cpu) &&
                  render_parts_append(owner, &cpu, p->tint) == RENDER_OK;
        mesh_cpu_deinit(&cpu);
        if (!ok)
            return false;
    }
    return true;
}
#endif

static bool drive_load(game_t *game, FILE *src)
{
    const uint32_t endian = 1;
    char version[4];
    uint32_t counts[2];
    if (*(const uint8_t *)&endian != 1 || sizeof(float) != 4 ||
        fread(version, 1, sizeof(version), src) != sizeof(version) ||
        memcmp(version, "ORB1", sizeof(version)) || fread(counts, sizeof(*counts), 2, src) != 2 ||
        !counts[0] || counts[0] > MAX_MESHES || counts[1] != FRAMES)
        return false;
    if (!drive_meshes(game, src, counts[0]))
        return false;
    for (size_t i = 0; i < FRAMES; ++i) {
        float *f = game->frames[i];
        if (!drive_numbers(src, f, FRAME_FLOATS) || f[10] <= 0 || f[10] >= 180)
            return false;
    }
    return fgetc(src) == EOF && !ferror(src);
}

static bool drive_render(game_t *game, size_t frame)
{
    const float *f = game->frames[frame];
    vec3_t eye = vec_make(f[4], f[5], f[6]);
    vec3_t forward = vec_sub(vec_make(f[7], f[8], f[9]), eye);
    scene_t *scene = &game->scene;
    if (scene_set_position(scene, game->truck, vec_make(f[0], f[1], f[2])) != SCENE_OK ||
        scene_set_euler(scene, game->truck, vec_make(0, f[3], 0)) != SCENE_OK ||
        scene_set_position(scene, game->eye, eye) != SCENE_OK ||
        scene_set_euler(scene, game->eye, camera_euler_from_forward(forward)) != SCENE_OK)
        return false;
    scene_update(scene);
    game->camera.cfg.lens.fov_y_rad = f[10] * MAT_PI / 180;
    render_pass_t pass = {
        .scene = scene, .camera = &game->camera, .env = ENV, .daylight = &SKY,
        .reflection_probe = &game->probe,
        .width_px = WIDTH, .height_px = HEIGHT, .fxaa = true, .samples = 4
    };
    return render_draw(&game->renderer, &pass) == RENDER_OK;
}

static bool drive_capture(game_t *game, size_t frame, uint8_t *rgba)
{
    char name[64], path[PATH_BYTES];
    snprintf(name, sizeof(name), "frame-%zu.ppm", frame);
    if (path_join(path, sizeof(path), game->directory, name) != PATH_OK ||
        !drive_render(game, frame) || render_read_rgba(rgba, WIDTH, HEIGHT) != RENDER_OK ||
        !render_device_is_ok())
        return false;
    FILE *file = fopen(path, "wbx");
    if (!file)
        return false;
    bool ok = fprintf(file, "P6\n%d %d\n255\n", WIDTH, HEIGHT) > 0;
    for (int y = HEIGHT - 1; y >= 0 && ok; --y) {
        uint8_t row[WIDTH * RGB];
        for (int x = 0; x < WIDTH; ++x)
            memcpy(row + x * RGB, rgba + (y * WIDTH + x) * RGBA, RGB);
        ok = fwrite(row, 1, sizeof(row), file) == sizeof(row);
    }
    return fclose(file) == 0 && ok;
}

static bool drive_stream(game_t *game, uint8_t *pixels)
{
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) == -1)
        return false;
#endif
    for (size_t i = 0; i < FRAMES; i++) {
        if (!drive_render(game, i) || render_read_rgba(pixels, WIDTH, HEIGHT) != RENDER_OK ||
            !render_device_is_ok() || fwrite(pixels, WIDTH * HEIGHT * RGBA, 1, stdout) != 1)
            return false;
    }
    return fflush(stdout) == 0;
}

static bool drive_report(const game_t *game)
{
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), game->directory, "timings.csv") != PATH_OK)
        return false;
    FILE *file = fopen(path, "wx");
    if (!file)
        return false;
    bool ok = fprintf(file, "frame,ms,cpu_ms,draws,triangles\n") > 0;
    for (size_t i = 0; i < FRAMES && ok; ++i) {
        const timing_t *s = &game->times[i];
        ok = fprintf(file, "%zu,%.6f,%.6f,%" PRIu64 ",%" PRIu64 "\n", i,
                     (double)s->elapsed_ns / 1e6, (double)s->cpu_ns / 1e6,
                     s->draws, s->triangles) > 0;
    }
    return fclose(file) == 0 && ok;
}

static bool drive_sample(game_t *game, size_t frame)
{
    uint8_t pixel[RGBA];
    uint64_t start = host_ticks_ns();
    if (!drive_render(game, frame))
        return false;
    uint64_t sent = host_ticks_ns();
    if (render_read_rgba(pixel, 1, 1) != RENDER_OK)
        return false;
    uint64_t end = host_ticks_ns();
    const perf_render_t *stats = &game->renderer.stats;
    game->times[frame] = (timing_t){
        .cpu_ns = sent - start, .elapsed_ns = end - start,
        .draws = stats->draw_calls, .triangles = stats->triangles
    };
    return sent >= start && end > sent && render_device_is_ok() && stats->triangles;
}

game_status_t game_create(game_t **out, int argc, char **argv)
{
    *out = NULL;
    bool stream = argc == 4 && strcmp(argv[3], "--stream-rgba") == 0;
    if (argc != 3 && !stream) {
        fprintf(stderr, "Usage: orbit_drive FILE OUTDIR [--stream-rgba]\n");
        return GAME_ERR;
    }
    game_t *g = *out = calloc(1, sizeof(*g));
    if (!g || window_create(&g->window, WINDOW) != WINDOW_OK)
        return GAME_ERR;
    int32_t width, height;
    window_drawable_size(g->window, &width, &height);
    const uint8_t white[] = {255, 255, 255, 255};
    texture_rgba8_t pixel = {white, sizeof(white), 1, 1};
    if (width < WIDTH || height < HEIGHT || render_init(&g->renderer) != RENDER_OK ||
        texture_upload_rgba(&g->white, pixel, TEXTURE_SRGB) != TEXTURE_OK ||
        scene_init(&g->scene) != SCENE_OK || camera_init(&g->camera, CAMERA) != CAMERA_OK ||
        scene_add(&g->scene, &g->eye, NN_NONE) != SCENE_OK ||
        scene_add(&g->scene, &g->truck, NN_NONE) != SCENE_OK ||
        scene_capture_ref(&g->scene, &g->camera.node, g->eye) != SCENE_OK)
        return GAME_ERR;
    if (!drive_grit(&g->grit) || !drive_probe(&g->probe, argv[2]))
        return GAME_ERR;
    FILE *src = fopen(argv[1], "rb");
    if (!src)
        return GAME_ERR;
    bool ok = drive_load(g, src);
    if (fclose(src) || !ok) {
        fprintf(stderr, "Invalid or unsupported ORB1 file\n");
        return GAME_ERR;
    }
    g->directory = argv[2];
    g->stream = stream;
    fprintf(stream ? stderr : stdout, "Renderer %s, %d x %d\n",
            render_device_name(), WIDTH, HEIGHT);
    return GAME_OK;
}

input_t *game_input(game_t *game)
{
    (void)game;
    return NULL;
}

game_status_t game_frame(game_t *game)
{
    /* Each callback returns without swapping. The measured interval excludes host pacing. */
    size_t frame = game->next < WARMUP ? game->next : game->next - WARMUP;
    if (!drive_sample(game, frame)) {
        fprintf(stderr, "Draw or readback failed on frame %zu\n", frame);
        return GAME_ERR;
    }
    if (++game->next < WARMUP + FRAMES)
        return GAME_OK;
    uint8_t *pixels = malloc(WIDTH * HEIGHT * RGBA);
    bool ok = pixels != NULL;
    for (size_t i = 0; i < sizeof(CAPTURES) / sizeof(*CAPTURES) && ok; ++i)
        ok = drive_capture(game, CAPTURES[i], pixels);
    if (ok && game->stream)
        ok = drive_stream(game, pixels);
    free(pixels);
    if (!ok || !drive_report(game))
        return GAME_ERR;
    fprintf(game->stream ? stderr : stdout, "Wrote %d frames, %dx scene MSAA\n",
            FRAMES, game->renderer.scene_samples);
    return GAME_DONE;
}

void game_destroy(game_t *game)
{
    if (!game)
        return;
    if (game->window) {
        for (size_t i = 0; i < MAX_MESHES; ++i) {
#ifdef NN3D_DRIVE_TINTS
            render_parts_deinit(&game->assemblies[i]);
#endif
            mesh_deinit(&game->meshes[i]);
        }
        texture_deinit(&game->white);
        texture_deinit(&game->grit);
        skybox_deinit(&game->probe);
        render_deinit(&game->renderer);
        window_destroy(game->window);
    }
    free(game);
}

#ifdef __EMSCRIPTEN__
/* The browser owns requestAnimationFrame and the timer queries. Use the native fixture
 * and the same draw function, without a blocking read after each timed submission. */
EMSCRIPTEN_KEEPALIVE game_t *drive_open(void)
{
    char *argv[] = {"orbit_drive", "/orbit.bin", "/tmp", NULL};
    game_t *game = NULL;
    if (game_create(&game, 3, argv) == GAME_OK)
        return game;
    game_destroy(game);
    return NULL;
}

EMSCRIPTEN_KEEPALIVE int32_t drive_frame(game_t *game, size_t frame)
{
    if (!game || frame >= FRAMES || !drive_render(game, frame))
        return 0;
    return game->renderer.scene_samples;
}

EMSCRIPTEN_KEEPALIVE bool drive_floating(const game_t *game)
{
    return game && game->renderer.scene_target.floating;
}

EMSCRIPTEN_KEEPALIVE double drive_draws(const game_t *game)
{
    return game ? (double)game->renderer.stats.draw_calls : 0;
}

EMSCRIPTEN_KEEPALIVE double drive_triangles(const game_t *game)
{
    return game ? (double)game->renderer.stats.triangles : 0;
}
#endif
