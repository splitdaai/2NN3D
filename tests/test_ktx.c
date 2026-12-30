/* Verify KTX2 ranges without a graphics context, including unaligned pack entries. */

#include <assert.h>
#include <stdio.h>

#include "../src/texture_ktx.h"
#include "test.h"

enum {
    KTX_TEST_CAPACITY = 512,
    KTX_TEST_INDEX = 80,
    KTX_TEST_DESCRIPTOR_OFFSET = 48,
    KTX_TEST_SIDE = 8,
    KTX_TEST_LEVELS = 4
};

/* Check validated expansion size, row order and checksum errors. */
static void test_ktx_lossless(void);

/* Exercise every truncated prefix of the borrowed complete fixture. */
static void test_ktx_prefixes(const uint8_t *data, size_t bytes);

/* Corrupt one byte of a borrowed fixture. Restore it before returning. */
static void test_ktx_mutation(uint8_t *data, size_t bytes, size_t offset, const char *label);

void test_ktx_run(void)
{
    test_ktx_lossless();
    uint8_t storage[KTX_TEST_CAPACITY + 1] = {0};
    uint8_t *data = storage + 1;
    FILE *file = fopen(NN3D_TEST_ROOT "/gpu/assets/rows.ktx2", "rb");
    if (!test_check(file != NULL, "open BC3 texture"))
        return;
    size_t bytes = fread(data, 1, KTX_TEST_CAPACITY, file);
    bool complete = feof(file) && !ferror(file);
    if (!test_check(fclose(file) == 0 && complete && bytes > KTX_TEST_INDEX, "read BC3 texture"))
        return;
    ktx_image_t image = {0};
    texture_status_t status = ktx_read_image(&image, data, bytes, TEXTURE_SRGB);
    if (!test_check(status == TEXTURE_OK, "Basis transcode is a supported GPU texture"))
        return;
    test_check(image.format == KTX_BC3 && image.count == KTX_TEST_LEVELS &&
               image.levels[0].width_px == KTX_TEST_SIDE && image.levels[0].bytes == 64 &&
               image.levels[0].blocks == data + bytes - 64 &&
               image.levels[KTX_TEST_LEVELS - 1].height_px == 1 &&
               image.levels[KTX_TEST_LEVELS - 1].blocks == data + bytes - 112,
               "complete mip chain occupies 112 bytes for 85 RGBA pixels");
    test_check(ktx_read_image(&image, data, bytes, TEXTURE_LINEAR) == TEXTURE_ERR_UNSUPPORTED,
               "sRGB blocks cannot be silently treated as linear");
    test_ktx_prefixes(data, bytes);
    test_ktx_mutation(data, bytes, KTX_TEST_DESCRIPTOR_OFFSET, "reject misplaced descriptor");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + 7, "reject overflowing 64-bit offset");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + 8, "reject wrong block length");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + 24, "reject overlapping mip payloads");
    test_ktx_mutation(data, bytes, 236, "reject incorrect orientation length");
    test_ktx_mutation(data, bytes, 256, "reject nonstandard row orientation");
}

static void test_ktx_lossless(void)
{
    uint8_t data[KTX_TEST_CAPACITY] = {0};
    FILE *file = fopen(NN3D_TEST_ROOT "/gpu/assets/plain.ktx2", "rb");
    if (!test_check(file != NULL, "open lossless texture"))
        return;
    size_t bytes = fread(data, 1, KTX_TEST_CAPACITY, file);
    bool complete = feof(file) && !ferror(file);
    if (!test_check(fclose(file) == 0 && complete && bytes > KTX_TEST_INDEX, "read zlib texture"))
        return;
    ktx_image_t image = {0};
    texture_status_t status = ktx_read_image(&image, data, bytes, TEXTURE_SRGB);
    if (!test_check(status == TEXTURE_OK && image.format == KTX_ZLIB_RGBA8 && image.count == 1,
                    "one bounded compressed RGBA stream"))
        return;
    uint8_t pixels[KTX_TEST_SIDE * KTX_TEST_SIDE * TEXTURE_CHANNELS] = {0};
    const ktx_level_t *level = &image.levels[0];
    status = ktx_decode_rgba(pixels, sizeof(pixels), level);
    test_check(status == TEXTURE_OK && !pixels[0] && pixels[2] == UINT8_MAX &&
               pixels[sizeof(pixels) - TEXTURE_CHANNELS] == UINT8_MAX,
               "decoded lossless KTX2 stores the blue row first");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + 16, "reject inconsistent expansion size");
    data[bytes - 1] ^= 1;
    test_check(ktx_decode_rgba(pixels, sizeof(pixels), level) == TEXTURE_ERR_DECODE,
               "reject corrupt zlib checksum");
}

static void test_ktx_prefixes(const uint8_t *data, size_t bytes)
{
    assert(data && bytes < KTX_TEST_CAPACITY);
    ktx_image_t image = {0};
    for (size_t i = 1; i < bytes; i++) {
        if (!test_check(ktx_read_image(&image, data, i, TEXTURE_SRGB) != TEXTURE_OK,
                        "reject truncated KTX2 before upload"))
            return;
    }
}

static void test_ktx_mutation(uint8_t *data, size_t bytes, size_t offset, const char *label)
{
    assert(data && label);
    if (!test_check(offset < bytes, "mutation lies in fixture"))
        return;
    uint8_t original = data[offset];
    data[offset] ^= 1;
    ktx_image_t image = {0};
    test_check(ktx_read_image(&image, data, bytes, TEXTURE_SRGB) != TEXTURE_OK, label);
    data[offset] = original;
}
