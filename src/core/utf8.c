/* Validate bounded UTF-8 independently of each caller's text policy. */

#include <assert.h>

#include "utf8.h"

enum {
    UTF8_PREFIX_BYTES = 2,
    UTF8_CONTINUATION_MIN = 0x80,
    UTF8_CONTINUATION_MAX = 0xbf
};

/* Second-byte limits exclude overlong forms, surrogates and values above U+10FFFF.
 * Each remaining byte must be an ordinary continuation. */
typedef struct {
    uint8_t first_min;
    uint8_t first_max;
    uint8_t second_min;
    uint8_t second_max;
    size_t remaining;
} utf8_range_t;

static const utf8_range_t UTF8_RANGES[] = {
    {.first_min = 0xc2, .first_max = 0xdf, .second_min = 0x80, .second_max = 0xbf, .remaining = 0},
    {.first_min = 0xe0, .first_max = 0xe0, .second_min = 0xa0, .second_max = 0xbf, .remaining = 1},
    {.first_min = 0xe1, .first_max = 0xec, .second_min = 0x80, .second_max = 0xbf, .remaining = 1},
    {.first_min = 0xed, .first_max = 0xed, .second_min = 0x80, .second_max = 0x9f, .remaining = 1},
    {.first_min = 0xee, .first_max = 0xef, .second_min = 0x80, .second_max = 0xbf, .remaining = 1},
    {.first_min = 0xf0, .first_max = 0xf0, .second_min = 0x90, .second_max = 0xbf, .remaining = 2},
    {.first_min = 0xf1, .first_max = 0xf3, .second_min = 0x80, .second_max = 0xbf, .remaining = 2},
    {.first_min = 0xf4, .first_max = 0xf4, .second_min = 0x80, .second_max = 0x8f, .remaining = 2}
};

/* Return the width of the first scalar in a nonempty borrowed span, or zero on error. */
static size_t utf8_scalar_bytes(const uint8_t *bytes, size_t size);

/* Return the static range for a non-ASCII lead byte, or NULL for an invalid lead. */
static const utf8_range_t *utf8_find_range(uint8_t lead);

bool utf8_is_valid(const uint8_t *bytes, size_t size)
{
    if (bytes == NULL)
        return size == 0;
    for (size_t offset = 0; offset < size;) {
        size_t width = utf8_scalar_bytes(bytes + offset, size - offset);
        if (!width)
            return false;
        assert(width <= size - offset);
        offset += width;
    }
    return true;
}

static size_t utf8_scalar_bytes(const uint8_t *bytes, size_t size)
{
    assert(bytes != NULL);
    assert(size > 0);
    if (bytes[0] < UTF8_CONTINUATION_MIN)
        return 1;
    const utf8_range_t *range = utf8_find_range(bytes[0]);
    if (!range || size < UTF8_PREFIX_BYTES + range->remaining)
        return 0;
    if (bytes[1] < range->second_min || bytes[1] > range->second_max)
        return 0;
    size_t width = UTF8_PREFIX_BYTES + range->remaining;
    for (size_t i = UTF8_PREFIX_BYTES; i < width; ++i) {
        if (bytes[i] < UTF8_CONTINUATION_MIN || bytes[i] > UTF8_CONTINUATION_MAX)
            return 0;
    }
    return width;
}

static const utf8_range_t *utf8_find_range(uint8_t lead)
{
    assert(lead >= UTF8_CONTINUATION_MIN);
    for (size_t i = 0; i < sizeof(UTF8_RANGES) / sizeof(UTF8_RANGES[0]); ++i) {
        const utf8_range_t *range = &UTF8_RANGES[i];
        if (lead >= range->first_min && lead <= range->first_max)
            return range;
    }
    return NULL;
}
