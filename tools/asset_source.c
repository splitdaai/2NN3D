/* Host-only bridge to the engine's exact OBJ and RGBA8 loaders. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/compiled.h"
#include "nn3d/mesh.h"
#include "nn3d/mesh_recipe.h"
#include "nn3d/texture.h"
#include "stb_image.h"

enum { SOURCE_ARGS = 4, SOURCE_MAX_DIM = 4096, SOURCE_FLOATS = 12 };
_Static_assert(sizeof(mesh_vertex_t) == SOURCE_FLOATS * sizeof(uint32_t), "vertex layout");

/* Write the native arrays of a borrowed mesh to an open file. Fails on short writes. */
static bool source_write_mesh(FILE *file, const mesh_cpu_t *mesh);

/* Parse an OBJ from disk. Fails on invalid geometry or a short write. */
static bool source_mesh(FILE *file, const char *path);

#ifdef NN3D_BATCH_RECIPE
/* Bake one named game mesh from an OBJ. Fails on load, recipe or write errors. */
static bool source_batch(FILE *file, const char *path, const char *name);
#endif

/* Expand the original image to the same four channels used by texture_load_2d. */
static bool source_texture(FILE *file, const char *path);

int main(int argc, char **argv)
{
    const uint32_t endian = 1;
    if (!*(const uint8_t *)&endian)
        return EXIT_FAILURE;
#ifdef NN3D_BATCH_RECIPE
    if (argc == SOURCE_ARGS - 1 && !strcmp(argv[1], "verify")) {
        mesh_cpu_t mesh = {0};
        compiled_status_t status = compiled_mesh_load(&mesh, argv[2]);
        mesh_cpu_deinit(&mesh);
        return status == COMPILED_OK ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == SOURCE_ARGS + 1 && !strcmp(argv[1], "batch")) {
        FILE *file = fopen(argv[3], "wbx");
        if (!file)
            return EXIT_FAILURE;
        bool ok = source_batch(file, argv[2], argv[4]);
        return fclose(file) == 0 && ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#endif
    if (argc != SOURCE_ARGS)
        return EXIT_FAILURE;
    FILE *file = fopen(argv[3], "wbx");
    if (!file)
        return EXIT_FAILURE;
    bool ok = (!strcmp(argv[1], "mesh") && source_mesh(file, argv[2])) ||
              (!strcmp(argv[1], "texture") && source_texture(file, argv[2]));
    return fclose(file) == 0 && ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool source_write_mesh(FILE *file, const mesh_cpu_t *mesh)
{
    assert(file && mesh);
    if (!mesh->vertices || !mesh->indices || mesh->vertex_count > UINT32_MAX ||
        mesh->index_count > UINT32_MAX)
        return false;
    uint32_t counts[] = {(uint32_t)mesh->vertex_count, (uint32_t)mesh->index_count};
    return fwrite(counts, sizeof(counts), 1, file) == 1 &&
           fwrite(mesh->vertices, sizeof(*mesh->vertices), mesh->vertex_count, file) ==
               mesh->vertex_count &&
           fwrite(mesh->indices, sizeof(*mesh->indices), mesh->index_count, file) ==
               mesh->index_count;
}

static bool source_mesh(FILE *file, const char *path)
{
    assert(file && path);
    mesh_cpu_t mesh = {0};
    if (mesh_cpu_parse_obj(&mesh, path) != MESH_OK)
        return false;
    bool ok = source_write_mesh(file, &mesh);
    mesh_cpu_deinit(&mesh);
    return ok;
}

#ifdef NN3D_BATCH_RECIPE
static bool source_batch(FILE *file, const char *path, const char *name)
{
    assert(file && path && name);
    mesh_cpu_t source = {0};
    if (mesh_cpu_parse_obj(&source, path) != MESH_OK)
        return false;
    mesh_cpu_t batch = {0};
    mesh_status_t status = game_build_mesh(&batch, &source, name);
    bool ok = status == MESH_OK && source_write_mesh(file, &batch);
    mesh_cpu_deinit(&batch);
    mesh_cpu_deinit(&source);
    return ok;
}
#endif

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
