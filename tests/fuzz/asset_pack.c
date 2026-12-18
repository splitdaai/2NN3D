/* Exercise the same path-based pack loader used by native games. */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "nn3d/asset_pack.h"

/* Write a fixture to the owned descriptor. Abort on harness I/O failure. */
static void fuzz_pack_write(int descriptor, const uint8_t *bytes, size_t size);

/* Probe the payload read when a seed key is present. */
static void fuzz_pack_read(asset_pack_t *pack, size_t file_size, const char *key);

/* Deviation: libFuzzer requires this exact callback name and signature. */
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    char path[] = "/tmp/nn3d-fuzz-pack-XXXXXX";
    int descriptor = mkstemp(path);
    if (descriptor < 0)
        abort();
    fuzz_pack_write(descriptor, bytes, size);
    asset_pack_t *pack = NULL;
    asset_pack_status_t status = asset_pack_create(&pack, path);
    if ((status == ASSET_PACK_OK) != (pack != NULL))
        abort();
    if (pack != NULL) {
        fuzz_pack_read(pack, size, "first.bin");
        fuzz_pack_read(pack, size, "second.bin");
    }
    asset_pack_destroy(pack);
    if (unlink(path) != 0)
        abort();
    return 0;
}

static void fuzz_pack_write(int descriptor, const uint8_t *bytes, size_t size)
{
    FILE *file = fdopen(descriptor, "wb");
    if (file == NULL)
        abort();
    if (fwrite(bytes, 1, size, file) != size)
        abort();
    if (fclose(file) != 0)
        abort();
}

static void fuzz_pack_read(asset_pack_t *pack, size_t file_size, const char *key)
{
    size_t size = 0;
    asset_pack_status_t status = asset_pack_size(pack, &size, key);
    if (status == ASSET_PACK_ERR_MISSING && size == 0)
        return;
    if (status != ASSET_PACK_OK || size == 0 || size > file_size)
        abort();
    uint8_t *payload = malloc(size);
    if (payload == NULL)
        abort();
    if (asset_pack_read(pack, payload, size, key) != ASSET_PACK_OK)
        abort();
    free(payload);
}
