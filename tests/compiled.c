/* Compare compiler output with the source loaders without a GPU. */
#include <stdlib.h>
#include <string.h>

#include "nn3d/compiled.h"
#include "stb_image.h"

/* Check triangle order, UVs, normals and tangents as well as positions. */
static bool test_mesh(const char *source, const char *compiled);

/* Compare all four channels, including alpha and row order. */
static bool test_image(const char *source, const char *compiled);

/* A failed decode must not leak a partial array to the caller. */
static bool test_reject(const char *path);

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "reject"))
        return test_reject(argv[2]) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc != 4)
        return EXIT_FAILURE;
    bool ok = (!strcmp(argv[1], "mesh") && test_mesh(argv[2], argv[3])) ||
              (!strcmp(argv[1], "texture") && test_image(argv[2], argv[3]));
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool test_mesh(const char *source, const char *compiled)
{
    mesh_cpu_t a = {0};
    mesh_cpu_t b = {0};
    texture_rgba8_t wrong = {0};
    bool ok = mesh_cpu_parse_obj(&a, source) == MESH_OK &&
              compiled_mesh_load(&b, compiled) == COMPILED_OK &&
              compiled_image_load(&wrong, compiled) == COMPILED_ERR_FORMAT &&
              a.vertex_count == b.vertex_count && a.index_count == b.index_count &&
              !memcmp(a.vertices, b.vertices, a.vertex_count * sizeof(*a.vertices)) &&
              !memcmp(a.indices, b.indices, a.index_count * sizeof(*a.indices));
    mesh_cpu_deinit(&a);
    mesh_cpu_deinit(&b);
    compiled_image_deinit(&wrong);
    return ok;
}

static bool test_image(const char *source, const char *compiled)
{
    int width = 0;
    int height = 0;
    int channels = 0;
    uint8_t *data = stbi_load(source, &width, &height, &channels, TEXTURE_CHANNELS);
    texture_rgba8_t image = {0};
    mesh_cpu_t wrong = {0};
    bool ok = data && compiled_image_load(&image, compiled) == COMPILED_OK &&
              compiled_mesh_load(&wrong, compiled) == COMPILED_ERR_FORMAT &&
              image.width_px == width && image.height_px == height &&
              image.bytes == (size_t)width * (size_t)height * TEXTURE_CHANNELS;
    /* The source loader returns top-first rows. GPU uploads start at the bottom. */
    size_t row = (size_t)width * TEXTURE_CHANNELS;
    for (int y = 0; ok && y < height; ++y) {
        size_t flipped = (size_t)(height - 1 - y);
        ok = !memcmp(data + flipped * row, image.pixels + (size_t)y * row, row);
    }
    mesh_cpu_deinit(&wrong);
    compiled_image_deinit(&image);
    compiled_image_deinit(&image);
    stbi_image_free(data);
    return ok && !image.pixels && !image.bytes;
}

static bool test_reject(const char *path)
{
    mesh_cpu_t mesh = {0};
    texture_rgba8_t image = {0};
    return compiled_mesh_load(&mesh, path) == COMPILED_ERR_FORMAT &&
           !mesh.vertices && !mesh.indices && !mesh.vertex_count && !mesh.index_count &&
           compiled_image_load(&image, path) == COMPILED_ERR_FORMAT &&
           !image.pixels && !image.bytes;
}
