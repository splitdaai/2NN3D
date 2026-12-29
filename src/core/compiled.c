/* Inflate only the requested asset. The file stores separate vertex and index streams. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/compiled.h"
#include "stb_image.h"

enum {
    COMPILED_MAGIC = 8,
    COMPILED_HEADER = 28,
    COMPILED_FIELDS = 12,
    COMPILED_MAX_DIM = 4096,
    COMPILED_MAX_VERTICES = 8192,
    COMPILED_MAX_INDICES = 32768,
    COMPILED_MAX_PACKED = 65 * 1024 * 1024,
    COMPILED_ADLER_MODULUS = 65521,
    COMPILED_ADLER_SHIFT = 16
};

/* tools/compile_asset.py writes the five little-endian words after the magic. */
typedef struct {
    char magic[COMPILED_MAGIC];
    uint32_t first;
    uint32_t second;
    uint32_t packed;
    uint32_t index_bytes;
    uint32_t checksum;
} compiled_header_t;

_Static_assert(sizeof(compiled_header_t) == COMPILED_HEADER, "compiled asset layout");
_Static_assert(sizeof(mesh_vertex_t) == COMPILED_FIELDS * sizeof(uint32_t), "vertex layout");

/* Check the file header before allocating either compressed or expanded storage. */
static compiled_status_t compiled_open(FILE **file, compiled_header_t *h, const char *path,
                                       const char *magic);

/* Accumulate an Adler-32 over the header fields and encoded bytes. */
static uint32_t compiled_adler(uint32_t sum, const void *bytes, size_t length);

/* Decode the exact buffers described by a validated header, rejecting trailing bytes. */
static compiled_status_t compiled_decode(FILE *file, const compiled_header_t *h,
                                         mesh_cpu_t *mesh, uint8_t *pixels);

/* Reject invalid mesh coordinates and out-of-range indices before publishing. */
static bool compiled_valid(const mesh_cpu_t *mesh);

compiled_status_t compiled_mesh_load(mesh_cpu_t *out, const char *path)
{
    if (!out || !path)
        return COMPILED_ERR_ARG;
    *out = (mesh_cpu_t){0};
    compiled_header_t h;
    FILE *file = NULL;
    compiled_status_t status = compiled_open(&file, &h, path, "NN3DM001");
    if (status != COMPILED_OK)
        return status;
    if (h.first > COMPILED_MAX_VERTICES || h.second > COMPILED_MAX_INDICES ||
        h.second % MESH_TRIANGLE_CORNERS || !h.index_bytes) {
        fclose(file);
        return COMPILED_ERR_FORMAT;
    }
    mesh_cpu_t mesh = {.vertex_count = h.first, .index_count = h.second};
    mesh.vertices = malloc(h.first * sizeof(*mesh.vertices));
    mesh.indices = malloc(h.second * sizeof(*mesh.indices));
    status = mesh.vertices && mesh.indices ? compiled_decode(file, &h, &mesh, NULL) :
                                             COMPILED_ERR_ALLOC;
    fclose(file);
    if (status == COMPILED_OK && !compiled_valid(&mesh))
        status = COMPILED_ERR_FORMAT;
    if (status != COMPILED_OK)
        mesh_cpu_deinit(&mesh);
    else
        *out = mesh;
    return status;
}

compiled_status_t compiled_image_load(texture_rgba8_t *out, const char *path)
{
    if (!out || !path)
        return COMPILED_ERR_ARG;
    *out = (texture_rgba8_t){0};
    compiled_header_t h;
    FILE *file = NULL;
    compiled_status_t status = compiled_open(&file, &h, path, "NN3DT001");
    if (status != COMPILED_OK)
        return status;
    if (h.first > COMPILED_MAX_DIM || h.second > COMPILED_MAX_DIM || h.index_bytes) {
        fclose(file);
        return COMPILED_ERR_FORMAT;
    }
    size_t size = (size_t)h.first * h.second * TEXTURE_CHANNELS;
    uint8_t *pixels = malloc(size);
    status = pixels ? compiled_decode(file, &h, NULL, pixels) : COMPILED_ERR_ALLOC;
    fclose(file);
    if (status == COMPILED_OK)
        *out = (texture_rgba8_t){pixels, size, (int32_t)h.first, (int32_t)h.second};
    else
        free(pixels);
    return status;
}

void compiled_image_deinit(texture_rgba8_t *image)
{
    if (!image)
        return;
    free((void *)image->pixels);
    *image = (texture_rgba8_t){0};
}

static compiled_status_t compiled_open(FILE **file, compiled_header_t *h, const char *path,
                                       const char *magic)
{
    const uint32_t endian = 1;
    *file = fopen(path, "rb");
    if (!*file)
        return COMPILED_ERR_FILE;
    if (*(const uint8_t *)&endian && fread(h, sizeof(*h), 1, *file) == 1 &&
        !memcmp(h->magic, magic, COMPILED_MAGIC) && h->first && h->second && h->packed &&
        h->packed <= COMPILED_MAX_PACKED && h->index_bytes <= COMPILED_MAX_PACKED - h->packed &&
        !fseek(*file, 0, SEEK_END) &&
        ftell(*file) == (long)(sizeof(*h) + h->packed + h->index_bytes) &&
        !fseek(*file, (long)sizeof(*h), SEEK_SET))
        return COMPILED_OK;
    fclose(*file);
    return COMPILED_ERR_FORMAT;
}

static uint32_t compiled_adler(uint32_t sum, const void *bytes, size_t length)
{
    const uint8_t *data = bytes;
    uint32_t a = sum & UINT16_MAX;
    uint32_t b = sum >> COMPILED_ADLER_SHIFT;
    for (size_t i = 0; i < length; ++i) {
        a = (a + data[i]) % COMPILED_ADLER_MODULUS;
        b = (b + a) % COMPILED_ADLER_MODULUS;
    }
    return (b << COMPILED_ADLER_SHIFT) | a;
}

static compiled_status_t compiled_decode(FILE *file, const compiled_header_t *h,
                                         mesh_cpu_t *mesh, uint8_t *pixels)
{
    size_t total = h->packed + h->index_bytes;
    char *data = malloc(total);
    if (!data)
        return COMPILED_ERR_ALLOC;
    uint32_t seed = compiled_adler(1, h, offsetof(compiled_header_t, checksum));
    bool valid = fread(data, 1, total, file) == total && fgetc(file) == EOF && !ferror(file) &&
                 compiled_adler(seed, data, total) == h->checksum;
    if (valid && mesh) {
        int vertices = (int)(h->first * sizeof(*mesh->vertices));
        int indices = (int)(h->second * sizeof(*mesh->indices));
        valid = stbi_zlib_decode_buffer((char *)mesh->vertices, vertices, data,
                                        (int)h->packed) == vertices &&
                stbi_zlib_decode_buffer((char *)mesh->indices, indices, data + h->packed,
                                        (int)h->index_bytes) == indices;
    } else if (valid) {
        int size = (int)(h->first * h->second * TEXTURE_CHANNELS);
        valid = stbi_zlib_decode_buffer((char *)pixels, size, data, (int)h->packed) == size;
    }
    free(data);
    return valid ? COMPILED_OK : COMPILED_ERR_FORMAT;
}

static bool compiled_valid(const mesh_cpu_t *mesh)
{
    for (size_t i = 0; i < mesh->index_count; ++i)
        if (mesh->indices[i] >= mesh->vertex_count)
            return false;
    for (size_t i = 0; i < mesh->vertex_count; ++i) {
        float fields[COMPILED_FIELDS];
        memcpy(fields, &mesh->vertices[i], sizeof(fields));
        for (size_t j = 0; j < COMPILED_FIELDS; ++j)
            if (!isfinite(fields[j]))
                return false;
    }
    return true;
}
