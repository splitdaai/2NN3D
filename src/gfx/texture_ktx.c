/* Upload pretranscoded KTX2 mips directly or use lossless RGBA with device mip generation. */

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/html5_webgl.h>
#endif

#include "../texture_ktx.h"
#include "gl.h"
#include "texture_alloc.h"

/* Extension-specific enums may be absent from the platform's core headers. */
typedef struct {
    GLenum linear;
    GLenum srgb;
    const char *desktop;
    const char *browser;
    const char *browser_srgb;
} texture_blocks_t;

static const texture_blocks_t TEXTURE_BLOCKS[] = {
    [KTX_BC3] = {0x83F3, 0x8C4F, "GL_EXT_texture_compression_s3tc",
                  "WEBGL_compressed_texture_s3tc", "WEBGL_compressed_texture_s3tc_srgb"},
    [KTX_ETC2_RGBA] = {0x9278, 0x9279, "GL_ARB_ES3_compatibility",
                       "WEBGL_compressed_texture_etc", NULL},
    [KTX_ASTC_4X4] = {0x93B0, 0x93D0, "GL_KHR_texture_compression_astc_ldr",
                      "WEBGL_compressed_texture_astc", NULL}
};

/* Decode a validated zlib stream into temporary RGBA storage before ordinary upload. */
static texture_status_t texture_upload_zlib(texture_t *out, const ktx_level_t *level,
                                            texture_space_t space);

/* Check support on this context, including the separate WebGL S3TC sRGB capability. */
static bool texture_has_blocks(const texture_blocks_t *codec, texture_space_t space);

/* Upload validated borrowed levels to an empty handle. Discard partial GL objects on error. */
static texture_status_t texture_upload_blocks(texture_t *out, const ktx_image_t *image,
                                              GLenum format);

/* Bound the file before allocation. The caller closes file and frees any returned buffer. */
static texture_status_t texture_read_blocks(FILE *file, uint8_t **out, size_t *bytes);

texture_status_t texture_load_ktx2_memory(texture_t *out, const void *data, size_t bytes,
                                          texture_space_t space)
{
    if (!out)
        return TEXTURE_ERR_ARG;
    *out = texture_empty();
    ktx_image_t image = {0};
    texture_status_t status = ktx_read_image(&image, data, bytes, space);
    if (status != TEXTURE_OK)
        return status;
    if (image.format == KTX_ZLIB_RGBA8)
        return texture_upload_zlib(out, image.levels, space);
    const texture_blocks_t *codec = &TEXTURE_BLOCKS[image.format];
    if (!texture_has_blocks(codec, space))
        return TEXTURE_ERR_UNSUPPORTED;
    GLenum format = space == TEXTURE_SRGB ? codec->srgb : codec->linear;
    return texture_upload_blocks(out, &image, format);
}

texture_status_t texture_load_ktx2(texture_t *out, const char *path, const char *fallback,
                                   texture_space_t space)
{
    if (!out || !path || (space != TEXTURE_LINEAR && space != TEXTURE_SRGB))
        return TEXTURE_ERR_ARG;
    *out = texture_empty();
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (fallback && errno == ENOENT)
            return texture_load_2d(out, fallback, space);
        return TEXTURE_ERR_DECODE;
    }
    size_t bytes = 0;
    uint8_t *data = NULL;
    texture_status_t status = texture_read_blocks(file, &data, &bytes);
    if (fclose(file) != 0)
        status = TEXTURE_ERR_DECODE;
    if (status == TEXTURE_OK)
        status = texture_load_ktx2_memory(out, data, bytes, space);
    free(data);
    if (status == TEXTURE_ERR_UNSUPPORTED && fallback)
        return texture_load_2d(out, fallback, space);
    return status;
}

static texture_status_t texture_upload_zlib(texture_t *out, const ktx_level_t *level,
                                            texture_space_t space)
{
    assert(out && level);
    size_t bytes = (size_t)level->width_px * (size_t)level->height_px * TEXTURE_CHANNELS;
    uint8_t *pixels = malloc(bytes);
    if (!pixels)
        return TEXTURE_ERR_LIMIT;
    texture_status_t status = ktx_decode_rgba(pixels, bytes, level);
    if (status == TEXTURE_OK) {
        texture_rgba8_t image = {
            .pixels = pixels, .bytes = bytes,
            .width_px = level->width_px, .height_px = level->height_px
        };
        status = texture_upload_rgba(out, image, space);
    }
    free(pixels);
    return status;
}

static bool texture_has_blocks(const texture_blocks_t *codec, texture_space_t space)
{
    assert(codec);
#ifdef __EMSCRIPTEN__
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE context = emscripten_webgl_get_current_context();
    if (!emscripten_webgl_enable_extension(context, codec->browser))
        return false;
    return space != TEXTURE_SRGB || !codec->browser_srgb ||
           emscripten_webgl_enable_extension(context, codec->browser_srgb);
#else
    (void)space;
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; i++) {
        const char *name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (name && strcmp(name, codec->desktop) == 0)
            return true;
    }
    return false;
#endif
}

static texture_status_t texture_upload_blocks(texture_t *out, const ktx_image_t *image,
                                              GLenum format)
{
    assert(out && !texture_is_live(*out));
    assert(image && image->count && image->count <= KTX_MAX_LEVELS);
    const ktx_level_t *base = image->levels;
    texture_status_t status = texture_alloc(out, base->width_px, base->height_px);
    if (status != TEXTURE_OK)
        return status;
    glBindTexture(GL_TEXTURE_2D, out->id);
    for (size_t i = 0; i < image->count; i++) {
        const ktx_level_t *level = &image->levels[i];
        glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)i, format, level->width_px,
                               level->height_px, 0, level->bytes, level->blocks);
        if (glGetError() != GL_NO_ERROR) {
            texture_deinit(out);
            return TEXTURE_ERR_GL;
        }
    }
    texture_set_repeat(GL_TEXTURE_2D);
    return TEXTURE_OK;
}

static texture_status_t texture_read_blocks(FILE *file, uint8_t **out, size_t *bytes)
{
    assert(file && out && bytes);
    if (fseek(file, 0, SEEK_END))
        return TEXTURE_ERR_DECODE;
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET))
        return TEXTURE_ERR_DECODE;
    if (length > KTX_MAX_BYTES)
        return TEXTURE_ERR_LIMIT;
    *bytes = (size_t)length;
    *out = malloc(*bytes);
    if (!*out)
        return TEXTURE_ERR_LIMIT;
    if (fread(*out, 1, *bytes, file) != *bytes)
        return TEXTURE_ERR_DECODE;
    return TEXTURE_OK;
}
