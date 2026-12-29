/* texture.c: owns image-file decoding and GPU texture objects. */

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/html5_webgl.h>
#endif

#include "gl.h"
#include "nn3d/texture.h"
#include "stb_image.h"

enum {
    /* Shared EXT and ARB tokens, absent from some core headers. */
    TEXTURE_ANISOTROPY = 0x84FE,
    TEXTURE_ANISOTROPY_LIMIT = 0x84FF,
    TEXTURE_MAX_DIM_PX = 4096
};

typedef struct {
    unsigned char *pixels;
    int32_t width_px;
    int32_t height_px;
} texture_image_t;

/* Check the current context on asset setup. Never cache support across contexts. */
static bool texture_has_anisotropy(void);

/* Anisotropy requires a 2D handle whose borrowed texture name still exists. */
static bool texture_is_live_2d(texture_t texture);

/* Return the current unit's 2D binding, or zero when unbound. */
static GLuint texture_bound_name(void);

/* Apply a clamped value >= 1 to the live texture. Zero selects readback instead.
 * Return the value without disturbing the active unit's binding. */
static float texture_access_anisotropy(texture_t texture, float value);

/* Is this a supported transfer function for the texture's RGB channels? */
static bool texture_is_space_valid(texture_space_t space);

/* Decodes a size-checked image to owned RGBA pixels. The caller frees pixels. */
static texture_status_t texture_decode(texture_image_t *out_image, const char *path);

/* Decode a bounded byte span to owned RGBA pixels. The caller frees pixels. */
static texture_status_t texture_decode_memory(texture_image_t *out_image, const void *data,
                                               size_t bytes);

/* Reject non-positive or oversized dimensions with TEXTURE_ERR_LIMIT before byte arithmetic. */
static texture_status_t texture_validate_dimensions(int32_t width_px, int32_t height_px);

/* Upload checked borrowed pixels into a required empty handle. Propagate allocation failure. */
static texture_status_t texture_upload_2d(texture_t *out_texture, texture_rgba8_t image,
                                          texture_space_t space);

/* Creates one texture object. Fails with TEXTURE_ERR_GL when the name is 0. */
static texture_status_t texture_alloc(texture_t *out_texture, int32_t width_px, int32_t height_px);

/* View a decoded image for upload. The decoder retains ownership. */
static texture_rgba8_t texture_borrow_image(const texture_image_t *image);

/* Upload pixels to a bound 2D texture or one face of a bound cubemap. */
static void texture_upload_image(GLenum target, texture_rgba8_t image, texture_space_t space);

/* Sets repeat sampling with mipmaps on the bound texture target. */
static void texture_set_repeat(uint32_t target);

/* Sets clamp sampling with mipmaps on the bound texture target. */
static void texture_set_clamp(uint32_t target);

/* Decodes one file into a face of the bound cubemap. face counts from +X. */
static texture_status_t texture_load_face(uint32_t face, const char *path,
                                          texture_space_t space);

texture_t texture_empty(void)
{
    return (texture_t){0};
}

bool texture_is_live(texture_t texture)
{
    return texture.id != 0;
}

texture_status_t texture_upload_rgba(texture_t *out_texture, texture_rgba8_t image,
                                     texture_space_t space)
{
    if (out_texture == NULL || image.pixels == NULL || !texture_is_space_valid(space))
        return TEXTURE_ERR_ARG;
    *out_texture = texture_empty();
    texture_status_t status = texture_validate_dimensions(image.width_px, image.height_px);
    if (status != TEXTURE_OK)
        return status;
    size_t pixels = (size_t)image.width_px * (size_t)image.height_px;
    if (image.bytes < pixels * TEXTURE_CHANNELS)
        return TEXTURE_ERR_ARG;
    return texture_upload_2d(out_texture, image, space);
}

texture_status_t texture_load_2d(texture_t *out_texture, const char *path,
                                 texture_space_t space)
{
    if (out_texture == NULL || path == NULL || !texture_is_space_valid(space))
        return TEXTURE_ERR_ARG;
    *out_texture = texture_empty();
    texture_image_t image = {0};
    texture_status_t status = texture_decode(&image, path);
    if (status != TEXTURE_OK)
        return status;
    status = texture_upload_2d(out_texture, texture_borrow_image(&image), space);
    stbi_image_free(image.pixels);
    return status;
}

texture_status_t texture_load_2d_memory(texture_t *out_texture, const void *data, size_t bytes,
                                        texture_space_t space)
{
    if (out_texture == NULL || data == NULL || bytes == 0 || !texture_is_space_valid(space))
        return TEXTURE_ERR_ARG;
    *out_texture = texture_empty();
    texture_image_t image = {0};
    texture_status_t status = texture_decode_memory(&image, data, bytes);
    if (status != TEXTURE_OK)
        return status;
    status = texture_upload_2d(out_texture, texture_borrow_image(&image), space);
    stbi_image_free(image.pixels);
    return status;
}

texture_status_t texture_load_cube(texture_t *out_texture, const char *const *paths,
                                   texture_space_t space)
{
    if (out_texture == NULL || paths == NULL || !texture_is_space_valid(space))
        return TEXTURE_ERR_ARG;
    *out_texture = texture_empty();
    texture_status_t status = texture_alloc(out_texture, 0, 0);
    if (status != TEXTURE_OK)
        return status;
    glBindTexture(GL_TEXTURE_CUBE_MAP, (GLuint)out_texture->id);
    for (uint32_t face = 0; face < (uint32_t)TEXTURE_CUBE_FACES; face++) {
        if (paths[face] == NULL) {
            texture_deinit(out_texture);
            return TEXTURE_ERR_ARG;
        }
        status = texture_load_face(face, paths[face], space);
        if (status != TEXTURE_OK) {
            texture_deinit(out_texture);
            return status;
        }
    }
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    texture_set_clamp(GL_TEXTURE_CUBE_MAP);
    return TEXTURE_OK;
}

float texture_anisotropy_limit(void)
{
    float limit = 1;
    if (texture_has_anisotropy())
        glGetFloatv(TEXTURE_ANISOTROPY_LIMIT, &limit);
    return limit;
}

texture_status_t texture_set_anisotropy(texture_t texture, float requested)
{
    if (!isfinite(requested) || requested < 0 || !texture_is_live_2d(texture))
        return TEXTURE_ERR_ARG;
    float limit = texture_anisotropy_limit();
    if (limit <= 1)
        return TEXTURE_OK;
    texture_access_anisotropy(texture, fminf(limit, fmaxf(1, requested)));
    return TEXTURE_OK;
}

float texture_anisotropy(texture_t texture)
{
    if (!texture_is_live_2d(texture))
        return 0;
    if (!texture_has_anisotropy())
        return 1;
    return texture_access_anisotropy(texture, 0);
}

bool texture_is_bound_2d(texture_t texture)
{
    return texture_is_live(texture) && texture_bound_name() == texture.id;
}

void texture_bind(texture_t texture, uint32_t unit)
{
    glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    glBindTexture(GL_TEXTURE_2D, (GLuint)texture.id);
}

void texture_deinit(texture_t *texture)
{
    if (texture == NULL)
        return;
    if (texture->id != 0) {
        GLuint name = (GLuint)texture->id;
        glDeleteTextures(1, &name);
    }
    *texture = texture_empty();
}

static bool texture_has_anisotropy(void)
{
#ifdef __EMSCRIPTEN__
    return emscripten_webgl_enable_extension(emscripten_webgl_get_current_context(),
                                             "EXT_texture_filter_anisotropic");
#else
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; i++) {
        const char *name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (name && (strcmp(name, "GL_EXT_texture_filter_anisotropic") == 0 ||
                     strcmp(name, "GL_ARB_texture_filter_anisotropic") == 0))
            return true;
    }
    return false;
#endif
}

static bool texture_is_live_2d(texture_t texture)
{
    return texture_is_live(texture) && texture.width_px > 0 && texture.height_px > 0 &&
           glIsTexture(texture.id) == GL_TRUE;
}

static GLuint texture_bound_name(void)
{
    GLint name = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &name);
    return (GLuint)name;
}

static float texture_access_anisotropy(texture_t texture, float value)
{
    assert(texture_is_live(texture));
    assert(value == 0 || value >= 1);
    GLuint previous = texture_bound_name();
    if (previous != texture.id)
        glBindTexture(GL_TEXTURE_2D, texture.id);
    if (value == 0) {
        glGetTexParameterfv(GL_TEXTURE_2D, TEXTURE_ANISOTROPY, &value);
    } else {
        glTexParameterf(GL_TEXTURE_2D, TEXTURE_ANISOTROPY, value);
    }
    if (previous != texture.id)
        glBindTexture(GL_TEXTURE_2D, previous);
    return value;
}

static bool texture_is_space_valid(texture_space_t space)
{
    return space == TEXTURE_SRGB || space == TEXTURE_LINEAR;
}

static texture_status_t texture_decode(texture_image_t *out_image, const char *path)
{
    assert(out_image != NULL && path != NULL);
    stbi_set_flip_vertically_on_load(1);
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char *pixels = stbi_load(path, &width, &height, &channels, TEXTURE_CHANNELS);
    if (pixels == NULL)
        return TEXTURE_ERR_DECODE;
    texture_image_t image = {
        .pixels = pixels, .width_px = (int32_t)width, .height_px = (int32_t)height
    };
    texture_status_t status = texture_validate_dimensions(image.width_px, image.height_px);
    if (status != TEXTURE_OK) {
        stbi_image_free(pixels);
        return status;
    }
    *out_image = image;
    return TEXTURE_OK;
}

static texture_status_t texture_decode_memory(texture_image_t *out_image, const void *data,
                                               size_t bytes)
{
    assert(out_image != NULL && data != NULL && bytes > 0);
    if (bytes > INT_MAX)
        return TEXTURE_ERR_LIMIT;
    int width = 0;
    int height = 0;
    if (!stbi_info_from_memory(data, (int)bytes, &width, &height, NULL))
        return TEXTURE_ERR_DECODE;
    texture_status_t status = texture_validate_dimensions(width, height);
    if (status != TEXTURE_OK)
        return status;
    stbi_set_flip_vertically_on_load(1);
    unsigned char *pixels = stbi_load_from_memory(
        data, (int)bytes, &width, &height, NULL, TEXTURE_CHANNELS);
    texture_image_t image = { .pixels = pixels, .width_px = width, .height_px = height };
    if (image.pixels == NULL)
        return TEXTURE_ERR_DECODE;
    *out_image = image;
    return TEXTURE_OK;
}

static texture_status_t texture_validate_dimensions(int32_t width_px, int32_t height_px)
{
    if (width_px <= 0 || height_px <= 0 ||
        width_px > TEXTURE_MAX_DIM_PX || height_px > TEXTURE_MAX_DIM_PX)
        return TEXTURE_ERR_LIMIT;
    return TEXTURE_OK;
}

static texture_status_t texture_upload_2d(texture_t *out_texture, texture_rgba8_t image,
                                          texture_space_t space)
{
    assert(out_texture != NULL && !texture_is_live(*out_texture));
    assert(image.pixels != NULL && texture_is_space_valid(space));
    texture_status_t status = texture_alloc(out_texture, image.width_px, image.height_px);
    if (status != TEXTURE_OK)
        return status;
    glBindTexture(GL_TEXTURE_2D, (GLuint)out_texture->id);
    texture_upload_image(GL_TEXTURE_2D, image, space);
    glGenerateMipmap(GL_TEXTURE_2D);
    texture_set_repeat(GL_TEXTURE_2D);
    static const uint8_t white[TEXTURE_CHANNELS] = {255, 255, 255, 255};
    out_texture->solid_white = image.width_px == 1 && image.height_px == 1 &&
                                memcmp(image.pixels, white, sizeof(white)) == 0;
    return TEXTURE_OK;
}

static texture_status_t texture_alloc(texture_t *out_texture, int32_t width_px, int32_t height_px)
{
    assert(out_texture != NULL && width_px >= 0 && height_px >= 0);
    GLuint name = 0;

    glGenTextures(1, &name);
    if (name == 0)
        return TEXTURE_ERR_GL;
    out_texture->id = (uint32_t)name;
    out_texture->width_px = width_px;
    out_texture->height_px = height_px;
    return TEXTURE_OK;
}

static texture_rgba8_t texture_borrow_image(const texture_image_t *image)
{
    assert(image != NULL && image->pixels != NULL);
    return (texture_rgba8_t){
        .pixels = image->pixels,
        .bytes = (size_t)image->width_px * (size_t)image->height_px * TEXTURE_CHANNELS,
        .width_px = image->width_px,
        .height_px = image->height_px
    };
}

static void texture_upload_image(GLenum target, texture_rgba8_t image, texture_space_t space)
{
    assert(image.pixels != NULL && texture_is_space_valid(space));
    GLint format = space == TEXTURE_SRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(target, 0, format, image.width_px, image.height_px, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, image.pixels);
}

static void texture_set_repeat(uint32_t target)
{
    glTexParameteri((GLenum)target, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri((GLenum)target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri((GLenum)target, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri((GLenum)target, GL_TEXTURE_WRAP_T, GL_REPEAT);
}

static texture_status_t texture_load_face(uint32_t face, const char *path,
                                          texture_space_t space)
{
    assert(face < TEXTURE_CUBE_FACES && path != NULL);
    texture_image_t image = {0};
    texture_status_t status = texture_decode(&image, path);
    if (status != TEXTURE_OK)
        return status;
    GLenum target = (GLenum)(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face);
    texture_upload_image(target, texture_borrow_image(&image), space);
    stbi_image_free(image.pixels);
    return TEXTURE_OK;
}

static void texture_set_clamp(uint32_t target)
{
    glTexParameteri((GLenum)target, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri((GLenum)target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri((GLenum)target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri((GLenum)target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri((GLenum)target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
}
