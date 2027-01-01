/* Verify KTX2 ranges without a graphics context, including unaligned pack entries. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/texture_ktx.h"
#include "test.h"

enum {
    KTX_TEST_CAPACITY = 512,
    KTX_TEST_WIDTH = 20,
    KTX_TEST_HEIGHT = 24,
    KTX_TEST_COUNT = 40,
    KTX_TEST_INDEX = 80,
    KTX_TEST_ENTRY = 24,
    KTX_TEST_LEVELS = 4,
    KTX_TEST_DESCRIPTOR = KTX_TEST_INDEX + KTX_TEST_LEVELS * KTX_TEST_ENTRY,
    KTX_TEST_BLOCK = 16,
    KTX_TEST_DESCRIPTOR_OFFSET = 48,
    KTX_TEST_METADATA_OFFSET = 56,
    KTX_TEST_SIDE = 8
};

/* Exercise the WebGL base-level constraint independently of smaller mip levels. */
static void test_ktx_dimensions(const uint8_t *data, size_t bytes);

/* Change only one layout field at a time on a private copy of the BC3 fixture. */
static void test_ktx_limits(const uint8_t *data, size_t bytes);

/* Remove the final level and repack the remaining valid index and payload. */
static void test_ktx_incomplete(const uint8_t *data, size_t bytes);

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
    test_ktx_dimensions(data, bytes);
    test_ktx_limits(data, bytes);
    test_ktx_incomplete(data, bytes);
    test_ktx_mutation(data, bytes, KTX_TEST_DESCRIPTOR_OFFSET, "reject misplaced descriptor");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + 7, "reject overflowing 64-bit offset");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + 8, "reject wrong block length");
    test_ktx_mutation(data, bytes, KTX_TEST_INDEX + KTX_TEST_ENTRY, "reject unaligned mip");
    test_ktx_mutation(data, bytes, KTX_TEST_DESCRIPTOR + 12, "reject wrong colour model");
    test_ktx_mutation(data, bytes, KTX_TEST_DESCRIPTOR + 15, "reject premultiplied alpha");
    test_ktx_mutation(data, bytes, 236, "reject incorrect orientation length");
    test_ktx_mutation(data, bytes, 256, "reject nonstandard row orientation");
}

static void test_ktx_dimensions(const uint8_t *data, size_t bytes)
{
    assert(data && bytes <= KTX_TEST_CAPACITY && bytes > KTX_TEST_DESCRIPTOR);
    /* A 4 by 8 image needs two blocks at level zero. At 1 or 2 by 8 the
     * payload and smaller levels still fit, but WebGL rejects the base. */
    uint8_t copy[KTX_TEST_CAPACITY];
    ktx_image_t image = {0};
    size_t sides[] = {KTX_TEST_WIDTH, KTX_TEST_HEIGHT};
    for (size_t i = 0; i < sizeof(sides) / sizeof(sides[0]); ++i) {
        memcpy(copy, data, bytes);
        copy[KTX_TEST_INDEX + 8] = 2 * KTX_TEST_BLOCK;
        copy[KTX_TEST_INDEX + 16] = 2 * KTX_TEST_BLOCK;
        size_t length = bytes - 2 * KTX_TEST_BLOCK;
        copy[sides[i]] = 4;
        test_check(ktx_read_image(&image, copy, length, TEXTURE_SRGB) == TEXTURE_OK,
                   "a four-pixel BC3 side and its partial mips are supported");
        for (uint8_t side = 1; side <= 2; ++side) {
            copy[sides[i]] = side;
            texture_status_t status = ktx_read_image(&image, copy, length, TEXTURE_SRGB);
            test_check(status == TEXTURE_ERR_UNSUPPORTED, "small BC3 base selects fallback");
        }
    }
}

static void test_ktx_limits(const uint8_t *data, size_t bytes)
{
    assert(data && bytes <= KTX_TEST_CAPACITY && bytes > KTX_TEST_DESCRIPTOR);
    ktx_image_t image = {0};
    uint8_t copy[KTX_TEST_CAPACITY];
    memcpy(copy, data, bytes);
    uint32_t width = 8192;
    memcpy(copy + KTX_TEST_WIDTH, &width, sizeof(width));
    test_check(ktx_read_image(&image, copy, bytes, TEXTURE_SRGB) == TEXTURE_ERR_LIMIT,
               "reject width above 4096");
    memcpy(copy, data, bytes);
    uint64_t offset = bytes - 4 * KTX_TEST_BLOCK;
    memcpy(copy + KTX_TEST_INDEX + KTX_TEST_ENTRY, &offset, sizeof(offset));
    test_check(ktx_read_image(&image, copy, bytes, TEXTURE_SRGB) == TEXTURE_ERR_DECODE,
               "reject aligned mip overlapping the base by one block");
    /* Reject an oversized byte count before reading any payload. */
    texture_status_t status = ktx_read_image(&image, data, KTX_MAX_BYTES + 1, TEXTURE_SRGB);
    test_check(status == TEXTURE_ERR_LIMIT, "reject file above KTX2 size limit");
}

static void test_ktx_incomplete(const uint8_t *data, size_t bytes)
{
    assert(data && bytes <= KTX_TEST_CAPACITY);
    const size_t last = KTX_TEST_INDEX + (KTX_TEST_LEVELS - 1) * KTX_TEST_ENTRY;
    const size_t shift = 2 * KTX_TEST_BLOCK;
    uint64_t payload = 0;
    memcpy(&payload, data + last, sizeof(payload));
    if (!test_check(payload >= KTX_TEST_DESCRIPTOR && payload + shift < bytes,
                    "known four-level BC3 fixture layout"))
        return;
    uint8_t copy[KTX_TEST_CAPACITY];
    memcpy(copy, data, bytes);
    /* Removing a 24-byte index entry moves the aligned data back 16 bytes.
     * Also omit the one-block 1 by 1 mip at the start of the payload. */
    copy[KTX_TEST_COUNT] = KTX_TEST_LEVELS - 1;
    copy[KTX_TEST_DESCRIPTOR_OFFSET] -= KTX_TEST_ENTRY;
    copy[KTX_TEST_METADATA_OFFSET] -= KTX_TEST_ENTRY;
    memcpy(copy + last, data + KTX_TEST_DESCRIPTOR, (size_t)payload - KTX_TEST_DESCRIPTOR);
    for (size_t index = KTX_TEST_INDEX; index < last; index += KTX_TEST_ENTRY) {
        uint64_t offset = 0;
        memcpy(&offset, data + index, sizeof(offset));
        offset -= shift;
        memcpy(copy + index, &offset, sizeof(offset));
    }
    size_t first = (size_t)payload + KTX_TEST_BLOCK;
    memcpy(copy + first - shift, data + first, bytes - first);
    ktx_image_t image = {0};
    test_check(ktx_read_image(&image, copy, bytes - shift, TEXTURE_SRGB) ==
                   TEXTURE_ERR_DECODE, "reject incomplete chain despite consistent mip ranges");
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
    data[bytes - 1] ^= 1;
    uint64_t length = bytes + 1;
    memcpy(data + KTX_TEST_INDEX + sizeof(uint64_t), &length, sizeof(length));
    test_check(ktx_read_image(&image, data, bytes, TEXTURE_SRGB) == TEXTURE_ERR_DECODE,
               "reject zlib payload longer than the file");
}

static void test_ktx_prefixes(const uint8_t *data, size_t bytes)
{
    assert(data && bytes < KTX_TEST_CAPACITY);
    ktx_image_t image = {0};
    for (size_t i = 1; i < bytes; i++) {
        uint8_t *prefix = malloc(i);
        if (!test_check(prefix != NULL, "allocate exact KTX2 prefix"))
            return;
        memcpy(prefix, data, i);
        texture_status_t status = ktx_read_image(&image, prefix, i, TEXTURE_SRGB);
        free(prefix);
        if (!test_check(status != TEXTURE_OK, "reject truncated KTX2 before upload"))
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
