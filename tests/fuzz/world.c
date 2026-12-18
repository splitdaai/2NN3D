/* Check acceptance invariants for bounded in-memory JSON manifests. */
#include <stdlib.h>

#include "nn3d/world.h"

/* Deviation: libFuzzer requires this exact callback name and signature. */
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    world_t *world = calloc(1, sizeof(*world));
    if (!world)
        return 0;
    world_error_t error = {0};
    world_status_t status = world_read(world, &error, (const char *)bytes, size);
    if (status == WORLD_OK && (world->count > SCENE_MAX_NODES || error.message))
        abort();
    if (status != WORLD_OK && (world->count != 0 || !error.message || error.offset > size))
        abort();
    free(world);
    return 0;
}
