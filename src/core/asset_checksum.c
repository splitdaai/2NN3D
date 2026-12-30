/* Adler-32 for compiled buffers and the trailing checksum of zlib streams. */

#include <assert.h>

#include "asset_checksum.h"

enum { ASSET_ADLER_MODULUS = 65521, ASSET_ADLER_SHIFT = 16 };

uint32_t asset_adler(uint32_t sum, const void *bytes, size_t length)
{
    assert(bytes || !length);
    const uint8_t *data = bytes;
    uint32_t a = sum & UINT16_MAX;
    uint32_t b = sum >> ASSET_ADLER_SHIFT;
    for (size_t i = 0; i < length; ++i) {
        a = (a + data[i]) % ASSET_ADLER_MODULUS;
        b = (b + a) % ASSET_ADLER_MODULUS;
    }
    return (b << ASSET_ADLER_SHIFT) | a;
}
