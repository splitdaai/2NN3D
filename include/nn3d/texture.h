#ifndef NN_TEXTURE_H
#define NN_TEXTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { TEXTURE_CUBE_FACES = 6, TEXTURE_CHANNELS = 4 };

/* Albedo and skies use TEXTURE_SRGB. Numeric data stays linear. Alpha is always linear. */
typedef enum {
    TEXTURE_LINEAR,
    TEXTURE_SRGB,
    TEXTURE_SPACE_COUNT
} texture_space_t;

typedef enum {
    TEXTURE_OK = 0,
    TEXTURE_ERR_ARG = -1,
    TEXTURE_ERR_DECODE = -2,
    TEXTURE_ERR_LIMIT = -3,
    TEXTURE_ERR_GL = -4,
    TEXTURE_ERR_UNSUPPORTED = -5
} texture_status_t;

/* Non-owning GPU handle. The loader calls texture_deinit once. */
typedef struct {
    uint32_t id;
    int32_t width_px;
    int32_t height_px;
    /* Loader-verified constant albedo. Clear before externally modifying texels. */
    bool solid_white;
} texture_t;

/* Borrowed, tightly packed RGBA8 rows. Row order is preserved.
 * Storage must span at least four bytes per pixel over both dimensions. */
typedef struct {
    const uint8_t *pixels;
    size_t bytes;
    int32_t width_px;
    int32_t height_px;
} texture_rgba8_t;

/* Clears a GPU handle. Does not touch the device. */
texture_t texture_empty(void);

/* True when the handle names a texture object. */
bool texture_is_live(texture_t texture);

/* Upload RGBA8 rows in caller order without flipping the image. Storage is
 * borrowed for this call. Release the resulting mipmapped texture with texture_deinit.
 * Missing storage, invalid encoding or short data returns TEXTURE_ERR_ARG.
 * Dimensions outside the loader's supported range return TEXTURE_ERR_LIMIT. */
texture_status_t texture_upload_rgba(texture_t *out_texture, texture_rgba8_t image,
                                     texture_space_t space);

/* Loads an 8-bit image file as an RGBA 2D texture.
 * Fails with TEXTURE_ERR_ARG on a NULL argument or unknown space, TEXTURE_ERR_DECODE when
 * the file is unreadable, TEXTURE_ERR_LIMIT for dimensions outside the supported range,
 * TEXTURE_ERR_GL when the device refuses the texture. */
texture_status_t texture_load_2d(texture_t *out_texture, const char *path,
                                 texture_space_t space);

/* Decode one bounded encoded image and upload it like texture_load_2d.
 * The input bytes are borrowed for the call. Returns TEXTURE_ERR_ARG for an
 * invalid argument, TEXTURE_ERR_DECODE for unrecognized or corrupt bytes,
 * TEXTURE_ERR_LIMIT for oversized inputs or unsupported dimensions, or
 * TEXTURE_ERR_GL if the device refuses the texture. */
texture_status_t texture_load_2d_memory(texture_t *out_texture, const void *data, size_t bytes,
                                        texture_space_t space);

/* Upload a bottom-first KTX2 as zlib RGBA8 or a full BC3, ETC2 RGBA or ASTC 4x4 mip chain.
 * Transcode Basis before shipping. Borrows bytes for the call. Returns TEXTURE_ERR_ARG
 * for invalid arguments, TEXTURE_ERR_DECODE for malformed input, TEXTURE_ERR_LIMIT for
 * oversized input, TEXTURE_ERR_UNSUPPORTED for unavailable formats or texture space,
 * or TEXTURE_ERR_GL on device failure. Release successful uploads with texture_deinit. */
texture_status_t texture_load_ktx2_memory(texture_t *out, const void *data, size_t bytes,
                                          texture_space_t space);

/* Read a GPU-ready KTX2 from path. If absent or unsupported, load fallback with
 * texture_load_2d when supplied. Borrows paths. Other failures match the memory loader. */
texture_status_t texture_load_ktx2(texture_t *out, const char *path, const char *fallback,
                                   texture_space_t space);

/* Loads six image files as a cubemap. Order is +X, -X, +Y, -Y, +Z, -Z.
 * paths holds TEXTURE_CUBE_FACES strings. Failure modes match texture_load_2d.
 * Fails with TEXTURE_ERR_ARG when paths is NULL. */
texture_status_t texture_load_cube(texture_t *out_texture, const char *const *paths,
                                   texture_space_t space);

/* Current context's anisotropic filtering limit, or 1 without the extension. */
float texture_anisotropy_limit(void);

/* Configure a live mipmapped 2D texture. Zero or one disables anisotropy.
 * Larger requests clamp to the device limit. No effect without extension support.
 * Invalid handles, cubemaps, negative or non-finite requests return TEXTURE_ERR_ARG.
 * Both anisotropy accessors preserve the active unit's 2D binding. */
texture_status_t texture_set_anisotropy(texture_t texture, float requested);

/* Read the actual device parameter. Returns 1 without support, 0 for invalid handles. */
float texture_anisotropy(texture_t texture);

/* True if this nonempty handle names the active unit's current 2D texture. */
bool texture_is_bound_2d(texture_t texture);

/* Binds the texture to a unit. */
void texture_bind(texture_t texture, uint32_t unit);

/* Deletes the texture object. Safe on an empty handle. */
void texture_deinit(texture_t *texture);

#endif /* NN_TEXTURE_H */
