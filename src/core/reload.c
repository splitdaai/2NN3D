/* Strict text input for material previews, shared with headless validation. */
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>

#include "nn3d/reload.h"

reload_status_t reload_material(scene_material_t *out, const char *text)
{
    if (!out || !text)
        return RELOAD_ERR_ARG;
    scene_material_t value = scene_material_default();
    float *fields[] = {
        &value.tint.x, &value.tint.y, &value.tint.z,
        &value.emissive.x, &value.emissive.y, &value.emissive.z,
        &value.emissive_strength, &value.metallic, &value.roughness
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (i && !isspace((unsigned char)*text))
            return RELOAD_ERR_MATERIAL;
        char *end = NULL;
        errno = 0;
        *fields[i] = strtof(text, &end);
        if (end == text || errno == ERANGE)
            return RELOAD_ERR_MATERIAL;
        text = end;
    }
    while (isspace((unsigned char)*text))
        ++text;
    if (*text || !scene_is_material_valid(&value))
        return RELOAD_ERR_MATERIAL;
    *out = value;
    return RELOAD_OK;
}
