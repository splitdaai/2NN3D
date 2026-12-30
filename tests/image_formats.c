/* Exercise two retained decoders plus inflate in a build without PNG. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_image.h"

enum { FORMAT_BMP = 1, FORMAT_PNM, FORMAT_PNG, FORMAT_ARGS };

/* Check a borrowed fixture path. Both metadata and pixel reads must agree. */
static bool formats_check_image(const char *path, bool supported);

/* The asset compiler stores deflated arrays independently of the image codec selection. */
static bool formats_check_inflate(void);

int main(int argc, char **argv)
{
    if (argc != FORMAT_ARGS)
        return EXIT_FAILURE;
    bool valid = formats_check_image(argv[FORMAT_BMP], true) &&
                 formats_check_image(argv[FORMAT_PNM], true) &&
                 formats_check_image(argv[FORMAT_PNG], false) &&
                 formats_check_inflate();
    return valid ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool formats_check_image(const char *path, bool supported)
{
    assert(path);
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    int width = 0;
    int height = 0;
    bool recognized = stbi_info_from_file(file, &width, &height, NULL) != 0;
    stbi_uc *pixels = stbi_load_from_file(file, &width, &height, NULL, STBI_rgb_alpha);
    bool decoded = pixels != NULL;
    stbi_image_free(pixels);
    int closed = fclose(file);
    return closed == 0 && recognized == supported && decoded == supported;
}

static bool formats_check_inflate(void)
{
    const char compressed[] = "\x78\x9c\xcb\xcb\x33\x4e\x01\x00\x03\xd0\x01\x74";
    const char expected[] = "nn3d";
    char decoded[sizeof(expected)] = {0};
    int size = stbi_zlib_decode_buffer(decoded, sizeof(decoded),
                                       compressed, sizeof(compressed) - 1);
    return size == sizeof(expected) - 1 && !memcmp(decoded, expected, sizeof(expected));
}
