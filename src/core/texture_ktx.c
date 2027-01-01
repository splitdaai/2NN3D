/* Validate the layout of GPU-ready KTX2 files before exposing any level to the renderer. */

#include <assert.h>
#include <string.h>

#include "../texture_ktx.h"
#include "asset_checksum.h"
#include "stb_image.h"

enum {
    KTX_SIGNATURE_BYTES = 12,
    KTX_HEADER_BYTES = 80,
    KTX_INDEX_BYTES = 24,
    KTX_MAX_SIDE = 1 << (KTX_MAX_LEVELS - 1),
    KTX_BLOCK_SIDE = 4,
    KTX_BLOCK_BYTES = 16,
    KTX_MAX_METADATA = 65536,
    KTX_DFD_MODEL = 12,
    KTX_DFD_PRIMARIES = 13,
    KTX_DFD_TRANSFER = 14,
    KTX_DFD_FLAGS = 15,
    KTX_DFD_DIMENSIONS = 16,
    KTX_DFD_PLANE = 20,
    KTX_TRANSFER_SRGB = 2,
    KTX_ZLIB = 3,
    KTX_ADLER_BYTES = 4,
    KTX_BYTE_BITS = 8
};

static const uint8_t KTX_SIGNATURE[KTX_SIGNATURE_BYTES] = {
    0xab, 'K', 'T', 'X', ' ', '2', '0', 0xbb, 0x0d, 0x0a, 0x1a, 0x0a
};

/* The little-endian disk header is copied so callers may supply unaligned bytes. */
typedef struct {
    uint8_t signature[KTX_SIGNATURE_BYTES];
    uint32_t format;
    uint32_t type_size;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t layers;
    uint32_t faces;
    uint32_t levels;
    uint32_t compression;
    uint32_t descriptor;
    uint32_t descriptor_bytes;
    uint32_t metadata;
    uint32_t metadata_bytes;
    uint64_t globals;
    uint64_t global_bytes;
} ktx_header_t;

typedef struct {
    uint64_t offset;
    uint64_t length;
    uint64_t expanded;
} ktx_index_t;

/* Vulkan format identifiers and their matching data format descriptor fields. */
typedef struct {
    uint32_t linear;
    uint32_t srgb;
    uint32_t model;
    uint32_t descriptor_bytes;
} ktx_codec_t;

static const ktx_codec_t KTX_CODECS[] = {
    [KTX_BC3] = {137, 138, 130, 60},
    [KTX_ETC2_RGBA] = {151, 152, 161, 60},
    [KTX_ASTC_4X4] = {157, 158, 162, 44},
    [KTX_ZLIB_RGBA8] = {37, 43, 1, 92}
};

_Static_assert(sizeof(ktx_header_t) == KTX_HEADER_BYTES, "KTX2 header");
_Static_assert(sizeof(ktx_index_t) == KTX_INDEX_BYTES, "KTX2 level index");

/* Require one 2D image with complete block mips or a single zlib-compressed base. */
static texture_status_t ktx_check_header(const ktx_header_t *header);

/* Resolve a supported format in the requested colour space. */
static texture_status_t ktx_select_codec(ktx_image_t *out, uint32_t format, texture_space_t space);

/* Check descriptor and key/value ranges before inspecting either. */
static bool ktx_has_layout(const ktx_header_t *header, size_t bytes, ktx_format_t format);

/* Accept only straight alpha, BT.709 primaries and the advertised block layout. */
static bool ktx_has_descriptor(const uint8_t *data, ktx_format_t format, texture_space_t space);

/* Require bottom-first data to match texture_load_2d. No implicit channel swizzles. */
static bool ktx_has_orientation(const uint8_t *data, size_t bytes);

/* A runtime-mipmapped RGBA8 image has one indexed stream starting after the metadata. */
static bool ktx_read_zlib(ktx_image_t *image, const ktx_header_t *header,
                          const uint8_t *data, size_t bytes);

/* Check levels in index order against the reverse physical order of their byte ranges. */
static bool ktx_read_levels(ktx_image_t *image, const ktx_header_t *header,
                             const uint8_t *data, size_t bytes);

/* Verify the indexed length before borrowing a level from the bounded buffer. */
static bool ktx_read_level(ktx_level_t *level, const uint8_t *data, size_t end, size_t index);

texture_status_t ktx_read_image(ktx_image_t *out, const void *data, size_t bytes,
                                texture_space_t space)
{
    if (!out || !data || !bytes || (space != TEXTURE_LINEAR && space != TEXTURE_SRGB))
        return TEXTURE_ERR_ARG;
    if (bytes > KTX_MAX_BYTES)
        return TEXTURE_ERR_LIMIT;
    if (bytes < KTX_HEADER_BYTES || memcmp(data, KTX_SIGNATURE, KTX_SIGNATURE_BYTES))
        return TEXTURE_ERR_DECODE;
    ktx_header_t header = {0};
    memcpy(&header, data, sizeof(header));
    texture_status_t status = ktx_check_header(&header);
    if (status != TEXTURE_OK)
        return status;

    ktx_image_t image = {.count = header.levels ? header.levels : 1};
    status = ktx_select_codec(&image, header.format, space);
    if (status != TEXTURE_OK)
        return status;
    /* WebGL permits partial BC3 blocks in the smaller mips only. */
    if (image.format == KTX_BC3 &&
        (header.width < KTX_BLOCK_SIDE || header.height < KTX_BLOCK_SIDE))
        return TEXTURE_ERR_UNSUPPORTED;
    const uint8_t *source = data;
    if (!ktx_has_layout(&header, bytes, image.format) ||
        !ktx_has_descriptor(source + header.descriptor, image.format, space) ||
        !ktx_has_orientation(source + header.metadata, header.metadata_bytes) ||
        !ktx_read_levels(&image, &header, source, bytes))
        return TEXTURE_ERR_DECODE;
    *out = image;
    return TEXTURE_OK;
}

texture_status_t ktx_decode_rgba(uint8_t *out, size_t bytes, const ktx_level_t *level)
{
    if (!out || !level || !level->blocks || level->bytes <= KTX_ADLER_BYTES ||
        !bytes || bytes > KTX_MAX_SIDE * KTX_MAX_SIDE * TEXTURE_CHANNELS)
        return TEXTURE_ERR_ARG;
    int size = stbi_zlib_decode_buffer((char *)out, (int)bytes, (const char *)level->blocks,
                                       level->bytes);
    if (size != (int)bytes)
        return TEXTURE_ERR_DECODE;
    uint32_t expected = 0;
    const uint8_t *checksum = level->blocks + level->bytes - KTX_ADLER_BYTES;
    for (size_t i = 0; i < KTX_ADLER_BYTES; i++) {
        expected = (expected << KTX_BYTE_BITS) | checksum[i];
    }
    return asset_adler(1, out, bytes) == expected ? TEXTURE_OK : TEXTURE_ERR_DECODE;
}

static texture_status_t ktx_check_header(const ktx_header_t *header)
{
    assert(header);
    const uint32_t endian = 1;
    if (!*(const uint8_t *)&endian || header->type_size != 1 || header->layers ||
        header->faces != 1 || header->depth ||
        header->globals || header->global_bytes)
        return TEXTURE_ERR_UNSUPPORTED;
    uint32_t width = header->width;
    uint32_t height = header->height;
    if (width > KTX_MAX_SIDE || height > KTX_MAX_SIDE || header->levels > KTX_MAX_LEVELS)
        return TEXTURE_ERR_LIMIT;
    if (!width || !height)
        return TEXTURE_ERR_DECODE;
    if (header->compression == KTX_ZLIB && !header->levels)
        return TEXTURE_OK;
    if (header->compression || !header->levels)
        return TEXTURE_ERR_UNSUPPORTED;
    if ((width & (width - 1)) || (height & (height - 1)))
        return TEXTURE_ERR_UNSUPPORTED;
    uint32_t longest = width > height ? width : height;
    return (1u << (header->levels - 1)) == longest ? TEXTURE_OK : TEXTURE_ERR_DECODE;
}

static texture_status_t ktx_select_codec(ktx_image_t *out, uint32_t format, texture_space_t space)
{
    assert(out);
    for (size_t i = 0; i < sizeof(KTX_CODECS) / sizeof(KTX_CODECS[0]); i++) {
        uint32_t linear = KTX_CODECS[i].linear;
        uint32_t srgb = KTX_CODECS[i].srgb;
        if (format == (space == TEXTURE_SRGB ? srgb : linear)) {
            out->format = (ktx_format_t)i;
            return TEXTURE_OK;
        }
    }
    return TEXTURE_ERR_UNSUPPORTED;
}

static bool ktx_has_layout(const ktx_header_t *header, size_t bytes, ktx_format_t format)
{
    assert(header && header->levels <= KTX_MAX_LEVELS);
    uint32_t count = header->levels ? header->levels : 1;
    return (format == KTX_ZLIB_RGBA8) == (header->compression == KTX_ZLIB) &&
           header->descriptor == KTX_HEADER_BYTES + KTX_INDEX_BYTES * count &&
           header->descriptor_bytes == KTX_CODECS[format].descriptor_bytes &&
           header->metadata == header->descriptor + header->descriptor_bytes &&
           header->metadata_bytes <= KTX_MAX_METADATA &&
           header->metadata + header->metadata_bytes <= bytes;
}

static bool ktx_has_descriptor(const uint8_t *data, ktx_format_t format, texture_space_t space)
{
    assert(data);
    const ktx_codec_t *codec = &KTX_CODECS[format];
    uint32_t length = 0;
    memcpy(&length, data, sizeof(length));
    uint8_t transfer = space == TEXTURE_SRGB ? KTX_TRANSFER_SRGB : 1;
    uint8_t dimension = format == KTX_ZLIB_RGBA8 ? 0 : KTX_BLOCK_SIDE - 1;
    uint8_t plane = format == KTX_ZLIB_RGBA8 ? TEXTURE_CHANNELS : KTX_BLOCK_BYTES;
    return length == codec->descriptor_bytes && data[KTX_DFD_MODEL] == codec->model &&
           data[KTX_DFD_PRIMARIES] == 1 && data[KTX_DFD_TRANSFER] == transfer &&
           !data[KTX_DFD_FLAGS] && data[KTX_DFD_DIMENSIONS] == dimension &&
           data[KTX_DFD_DIMENSIONS + 1] == dimension &&
           data[KTX_DFD_PLANE] == plane;
}

static bool ktx_has_orientation(const uint8_t *data, size_t bytes)
{
    assert(data && bytes <= KTX_MAX_METADATA);
    static const char orientation[] = "KTXorientation\0ru";
    static const char writer[] = "KTXwriter";
    static const char params[] = "KTXwriterScParams";
    bool found = false;
    size_t word = sizeof(uint32_t);
    while (bytes >= word) {
        uint32_t length = 0;
        memcpy(&length, data, word);
        if (length > bytes - word || length < sizeof(writer))
            return false;
        if (!found && length == sizeof(orientation) && !memcmp(data + word, orientation, length))
            found = true;
        else if (memcmp(data + word, writer, sizeof(writer)) &&
                 (length < sizeof(params) || memcmp(data + word, params, sizeof(params))))
            return false;
        size_t step = word + (length + word - 1) / word * word;
        if (step > bytes)
            return false;
        data += step;
        bytes -= step;
    }
    return found && !bytes;
}

static bool ktx_read_zlib(ktx_image_t *image, const ktx_header_t *header,
                          const uint8_t *data, size_t bytes)
{
    assert(image && header && data && image->count == 1);
    ktx_index_t entry = {0};
    memcpy(&entry, data + KTX_HEADER_BYTES, sizeof(entry));
    size_t start = header->metadata + header->metadata_bytes;
    size_t unpacked = (size_t)header->width * header->height * TEXTURE_CHANNELS;
    if (entry.offset != start || entry.length != bytes - start ||
        entry.length <= KTX_ADLER_BYTES || entry.expanded != unpacked)
        return false;
    image->levels[0] = (ktx_level_t){
        .blocks = data + start, .bytes = (int32_t)entry.length,
        .width_px = (int32_t)header->width, .height_px = (int32_t)header->height
    };
    return true;
}

static bool ktx_read_levels(ktx_image_t *image, const ktx_header_t *header,
                             const uint8_t *data, size_t bytes)
{
    assert(image && header && data && image->count <= KTX_MAX_LEVELS);
    if (image->format == KTX_ZLIB_RGBA8)
        return ktx_read_zlib(image, header, data, bytes);
    int32_t width = (int32_t)header->width;
    int32_t height = (int32_t)header->height;
    for (size_t i = 0; i < image->count; i++) {
        ktx_level_t *level = &image->levels[i];
        level->width_px = width;
        level->height_px = height;
        if (!ktx_read_level(level, data, bytes, i))
            return false;
        bytes -= (size_t)level->bytes;
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
    }
    size_t end = header->metadata + header->metadata_bytes;
    return bytes >= end && bytes - end < KTX_BLOCK_BYTES;
}

static bool ktx_read_level(ktx_level_t *level, const uint8_t *data, size_t end, size_t index)
{
    assert(level && data && index < KTX_MAX_LEVELS);
    assert(level->width_px > 0 && level->height_px > 0);
    int32_t columns = 1 + (level->width_px - 1) / KTX_BLOCK_SIDE;
    int32_t rows = 1 + (level->height_px - 1) / KTX_BLOCK_SIDE;
    size_t length = (size_t)(columns * rows * KTX_BLOCK_BYTES);
    ktx_index_t entry = {0};
    memcpy(&entry, data + KTX_HEADER_BYTES + index * KTX_INDEX_BYTES, sizeof(entry));
    if (length > end || entry.offset != end - length || entry.offset % KTX_BLOCK_BYTES ||
        entry.length != length || entry.expanded != length)
        return false;
    level->blocks = data + (end - length);
    level->bytes = (int32_t)length;
    return true;
}
