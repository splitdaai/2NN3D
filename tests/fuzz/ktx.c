/* Exercise the same bounded KTX2 reader as the headless texture tests. */

#include "../../src/texture_ktx.h"

enum { KTX_DECODE_SIDE = 64 };

/* Deviation: libFuzzer requires this exact callback name and signature. */
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    ktx_image_t image = {0};
    if (ktx_read_image(&image, bytes, size, TEXTURE_SRGB) != TEXTURE_OK &&
        ktx_read_image(&image, bytes, size, TEXTURE_LINEAR) != TEXTURE_OK)
        return 0;
    const ktx_level_t *level = &image.levels[0];
    if (image.format == KTX_ZLIB_RGBA8 && level->width_px <= KTX_DECODE_SIDE &&
        level->height_px <= KTX_DECODE_SIDE) {
        uint8_t pixels[KTX_DECODE_SIDE * KTX_DECODE_SIDE * TEXTURE_CHANNELS];
        size_t length = (size_t)level->width_px * (size_t)level->height_px * TEXTURE_CHANNELS;
        (void)ktx_decode_rgba(pixels, length, level);
    }
    return 0;
}
