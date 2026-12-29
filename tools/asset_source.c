/* Host-only bridge to the engine's exact OBJ and RGBA8 loaders. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/mesh.h"
#include "nn3d/texture.h"
#include "stb_image.h"

enum { SOURCE_ARGS = 4, SOURCE_MAX_DIM = 4096, SOURCE_FLOATS = 12 };
_Static_assert(sizeof(mesh_vertex_t) == SOURCE_FLOATS * sizeof(uint32_t), "vertex layout");

/* Write two counts, then the native arrays used by mesh_upload. */
static bool source_mesh(FILE *file, const char *path);

/* Expand the original image to the same four channels used by texture_load_2d. */
static bool source_texture(FILE *file, const char *path);

int main(int argc, char **argv)
{
    const uint32_t endian = 1;
    if (argc != SOURCE_ARGS || !*(const uint8_t *)&endian)
        return EXIT_FAILURE;
    FILE *file = fopen(argv[3], "wbx");
    if (!file)
        return EXIT_FAILURE;
    bool ok = (!strcmp(argv[1], "mesh") && source_mesh(file, argv[2])) ||
              (!strcmp(argv[1], "texture") && source_texture(file, argv[2]));
    return fclose(file) == 0 && ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool source_mesh(FILE *file, const char *path)
{
    mesh_cpu_t mesh = {0};
    if (mesh_cpu_parse_obj(&mesh, path) != MESH_OK)
        return false;
    uint32_t counts[] = {(uint32_t)mesh.vertex_count, (uint32_t)mesh.index_count};
    bool ok = fwrite(counts, sizeof(counts), 1, file) == 1 &&
              fwrite(mesh.vertices, sizeof(*mesh.vertices), mesh.vertex_count, file) ==
                  mesh.vertex_count &&
              fwrite(mesh.indices, sizeof(*mesh.indices), mesh.index_count, file) ==
                  mesh.index_count;
    mesh_cpu_deinit(&mesh);
    return ok;
}

static bool source_texture(FILE *file, const char *path)
{
    int width = 0;
    int height = 0;
    int channels = 0;
    if (!stbi_info(path, &width, &height, &channels) || width <= 0 || height <= 0 ||
        width > SOURCE_MAX_DIM || height > SOURCE_MAX_DIM)
        return false;
    /* texture_load_2d flips file rows before uploading them to the GPU. */
    stbi_set_flip_vertically_on_load(1);
    uint8_t *data = stbi_load(path, &width, &height, &channels, TEXTURE_CHANNELS);
    if (!data)
        return false;
    uint32_t counts[] = {(uint32_t)width, (uint32_t)height};
    size_t bytes = (size_t)width * (size_t)height * TEXTURE_CHANNELS;
    bool ok = fwrite(counts, sizeof(counts), 1, file) == 1 && fwrite(data, 1, bytes, file) == bytes;
    stbi_image_free(data);
    return ok;
}
