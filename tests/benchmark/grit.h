/* The browser comparison and the full drive use the same seamless sand texture. */
#ifndef NN3D_TEST_GRIT_H
#define NN3D_TEST_GRIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { GRIT_EDGE = 512, GRIT_CHANNELS = 4, GRIT_BYTES = GRIT_EDGE * GRIT_EDGE * GRIT_CHANNELS };

/* Fill a borrowed sRGB tile. Reject a null buffer or a size other than GRIT_BYTES. */
bool grit_pixels(uint8_t *pixels, size_t bytes);

#endif
