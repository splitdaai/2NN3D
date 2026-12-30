#ifndef NN_TEXTURE_KTX_H
#define NN_TEXTURE_KTX_H

#include "nn3d/texture.h"

enum {
    KTX_MAX_LEVELS = 13,
    KTX_MAX_BYTES = 24 * 1024 * 1024
};

typedef enum {
    KTX_BC3,
    KTX_ETC2_RGBA,
    KTX_ASTC_4X4,
    KTX_ZLIB_RGBA8
} ktx_format_t;

/* Borrowed 4 by 4 blocks or a single zlib stream. */
typedef struct {
    const uint8_t *blocks;
    int32_t bytes;
    int32_t width_px;
    int32_t height_px;
} ktx_level_t;

/* Level zero is the full image. Block formats include every mip down to one pixel. */
typedef struct {
    ktx_format_t format;
    size_t count;
    ktx_level_t levels[KTX_MAX_LEVELS];
} ktx_image_t;

/* Check a borrowed, pretranscoded 2D KTX2. On success, out borrows its level payloads.
 * Report unsupported codecs separately from invalid files or excessive dimensions. */
texture_status_t ktx_read_image(ktx_image_t *out, const void *data, size_t bytes,
                                texture_space_t space);

/* Inflate the validated zlib stream into caller storage. Reject mismatched size or checksum. */
texture_status_t ktx_decode_rgba(uint8_t *out, size_t bytes, const ktx_level_t *level);

#endif /* NN_TEXTURE_KTX_H */
