#ifndef NN_TEXTURE_ALLOC_H
#define NN_TEXTURE_ALLOC_H

#include "nn3d/texture.h"

/* Creates one texture object. Fails with TEXTURE_ERR_GL when the name is 0. */
texture_status_t texture_alloc(texture_t *out_texture, int32_t width_px, int32_t height_px);

/* Sets repeat sampling with mipmaps on the bound texture target. */
void texture_set_repeat(uint32_t target);

#endif /* NN_TEXTURE_ALLOC_H */
