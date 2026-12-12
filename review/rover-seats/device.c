/* Only the display and sound device are stubbed. The checkout supplies OBJ parsing,
 * height data, course bindings, the room, predictions and the chase camera. */

#include "demo.h"
#include "nn3d/mesh_gpu.h"

mesh_status_t mesh_upload(mesh_t *out, const mesh_cpu_t *cpu)
{
    (void)cpu;
    *out = (mesh_t){.vao = 1};
    return MESH_OK;
}

void mesh_deinit(mesh_t *mesh)
{
    *mesh = (mesh_t){0};
}

texture_status_t texture_load_2d(texture_t *texture, const char *path)
{
    (void)path;
    *texture = (texture_t){.id = 1};
    return TEXTURE_OK;
}

texture_status_t texture_upload_rgba(texture_t *out, const uint8_t *pixels,
                                      int32_t width_px, int32_t height_px)
{
    (void)pixels;
    *out = (texture_t){.id = 1, .width_px = width_px, .height_px = height_px};
    return TEXTURE_OK;
}

bool texture_is_live(texture_t texture)
{
    return texture.id != 0;
}

void texture_deinit(texture_t *texture)
{
    *texture = (texture_t){0};
}

skybox_status_t skybox_load(skybox_t *sky, const char *const *paths)
{
    (void)sky;
    (void)paths;
    return SKYBOX_OK;
}

void skybox_deinit(skybox_t *sky)
{
    *sky = (skybox_t){0};
}

audio_status_t audio_sound_create(audio_sound_t **out, const char *path)
{
    (void)path;
    *out = NULL;
    return AUDIO_OK;
}

void audio_sound_destroy(audio_sound_t *sound)
{
    (void)sound;
}

audio_status_t audio_sound_play(audio_sound_t *sound)
{
    (void)sound;
    return AUDIO_ERR_DEVICE;
}

render_status_t render_draw_hud_text(renderer_t *r, hud_view_t v, const char *s, hud_text_style_t t)
{
    (void)r;
    (void)v;
    (void)s;
    (void)t;
    return RENDER_OK;
}

render_status_t render_draw_hud_rect(renderer_t *r, hud_view_t v, hud_rect_t rect, vec3_t color)
{
    (void)r;
    (void)v;
    (void)rect;
    (void)color;
    return RENDER_OK;
}
