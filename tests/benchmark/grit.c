/* Generate the seamless sand texture shared by both drive tests. */
#include <assert.h>
#include <math.h>

#include "grit.h"

enum {
    GRIT_MAX_STEP = GRIT_EDGE / 4,
    GRIT_ALPHA = GRIT_CHANNELS - 1,
    GRIT_FIRST_SHIFT = 13,
    GRIT_SECOND_SHIFT = 16,
    GRIT_BYTE_SHIFT = 24
};

static const float GRIT_BASE = 184.0f;
static const float GRIT_CONTRAST = 39.0f;
static const uint32_t GRIT_MIX_A = 0x85ebca6bu;
static const uint32_t GRIT_MIX_B = 0xc2b2ae35u;

/* Write a grayscale RGBA texel into a borrowed, non-null tile at a valid coordinate. */
static void grit_write_texel(uint8_t *pixels, uint32_t x, uint32_t y);

/* Interpolate a repeating noise octave with a power-of-two grid spacing. */
static float grit_octave(uint32_t x, uint32_t y, uint32_t step);

/* Wrap the grid coordinates before hashing to keep the tile seamless. */
static float grit_grain(uint32_t x, uint32_t y, uint32_t mask);

bool grit_pixels(uint8_t *pixels, size_t bytes)
{
    if (!pixels || bytes != GRIT_BYTES)
        return false;
    for (uint32_t y = 0; y < GRIT_EDGE; ++y) {
        for (uint32_t x = 0; x < GRIT_EDGE; ++x) {
            grit_write_texel(pixels, x, y);
        }
    }
    return true;
}

static void grit_write_texel(uint8_t *pixels, uint32_t x, uint32_t y)
{
    assert(pixels);
    assert(x < GRIT_EDGE && y < GRIT_EDGE);
    float value = 0;
    for (uint32_t step = 1; step <= GRIT_MAX_STEP; step <<= 1) {
        value += grit_octave(x, y, step);
    }
    uint8_t grey = (uint8_t)fminf(UINT8_MAX, GRIT_BASE + GRIT_CONTRAST * value);
    uint8_t *texel = pixels + (y * GRIT_EDGE + x) * GRIT_CHANNELS;
    for (size_t i = 0; i < GRIT_ALPHA; ++i) {
        texel[i] = grey;
    }
    texel[GRIT_ALPHA] = UINT8_MAX;
}

static float grit_octave(uint32_t x, uint32_t y, uint32_t step)
{
    assert(step > 0 && step <= GRIT_MAX_STEP);
    assert((step & (step - 1)) == 0);
    uint32_t a = x / step;
    uint32_t b = y / step;
    uint32_t mask = GRIT_EDGE / step - 1;
    float u = (float)(x % step) / (float)step;
    float v = (float)(y % step) / (float)step;
    float lo = (1 - u) * grit_grain(a, b, mask) + u * grit_grain(a + 1, b, mask);
    float hi = (1 - u) * grit_grain(a, b + 1, mask) + u * grit_grain(a + 1, b + 1, mask);
    return (1 - v) * lo + v * hi;
}

static float grit_grain(uint32_t x, uint32_t y, uint32_t mask)
{
    assert(mask < GRIT_EDGE);
    uint32_t n = (x & mask) + GRIT_EDGE * (y & mask);
    n ^= n >> GRIT_FIRST_SHIFT;
    n *= GRIT_MIX_A;
    n ^= n >> GRIT_SECOND_SHIFT;
    n *= GRIT_MIX_B;
    return (float)(n >> GRIT_BYTE_SHIFT) / UINT8_MAX - 0.5f;
}
