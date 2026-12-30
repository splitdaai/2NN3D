/* render_forward.c: own one reusable clustered light texture per renderer. */

#include <assert.h>
#include <stdlib.h>

#include "gl.h"
#include "glsl.h"
#include "light_tiles.h"
#include "render_forward.h"
#include "render_material.h"
#include "render_units.h"

enum { FORWARD_MIN_TEXTURE_SIZE = 2048 };

_Static_assert((int)LIGHT_TILES_HEIGHT <= FORWARD_MIN_TEXTURE_SIZE,
               "Forward table must fit WebGL 2");
_Static_assert(LIGHT_TILES_TEXELS >= GLSL_VECTORS_PER_LIGHT, "Each emitter occupies one row");

struct render_forward {
    light_tiles_t tiles;
    GLuint texture;
};

/* Select the atlas without disturbing the albedo binding on the active renderer. */
static void render_forward_select(renderer_t *renderer, GLuint texture);

render_status_t render_forward_prepare(renderer_t *renderer, render_pass_t *sampled)
{
    assert(renderer && sampled);
    size_t count = sampled->local_lights.count;
    if (!count || count > LIGHT_CLUSTER_MAX)
        sampled->clustered_lights = false;
    if (!sampled->clustered_lights || renderer->forward)
        return RENDER_OK;
    struct render_forward *state = calloc(1, sizeof(*state));
    if (!state)
        return RENDER_ERR_LIMIT;
    glGenTextures(1, &state->texture);
    if (!state->texture) {
        free(state);
        return RENDER_ERR_GL;
    }
    render_forward_select(renderer, state->texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, LIGHT_TILES_TEXELS, LIGHT_TILES_HEIGHT, 0,
                 GL_RGBA, GL_FLOAT, NULL);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &state->texture);
        free(state);
        return RENDER_ERR_GL;
    }
    renderer->forward = state;
    return RENDER_OK;
}

void render_forward_upload(renderer_t *renderer, light_list_t list, mat4_t clip)
{
    assert(renderer && renderer->forward);
    assert(list.lights && list.count && list.count <= LIGHT_CLUSTER_MAX);
    struct render_forward *state = renderer->forward;
    light_tiles_t *tiles = &state->tiles;
    light_tiles_build(tiles, list, clip);
    for (size_t i = 0; i < list.count; ++i)
        render_pack_light(tiles->rows[LIGHT_TILES_COUNT + i], &list.lights[i]);
    render_forward_select(renderer, state->texture);
    GLsizei height = LIGHT_TILES_COUNT + (GLsizei)list.count;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, LIGHT_TILES_TEXELS, height, GL_RGBA, GL_FLOAT,
                    tiles->rows);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
}

void render_forward_bind(const renderer_t *renderer, const render_mesh_program_t *mesh,
                         const render_pass_t *pass)
{
    assert(renderer && mesh && pass);
    if (mesh->local_count < 0)
        return;
    if (!pass->clustered_lights) {
        glUniform1i(mesh->forward_map, RENDER_UNIT_ALBEDO);
        if (!pass->local_lights.count)
            glUniform1i(mesh->local_count, 0);
        return;
    }
    assert(renderer->forward && pass->local_lights.count <= LIGHT_CLUSTER_MAX);
    const render_target_t *target = &renderer->scene_target;
    glUniform1i(mesh->forward_map, RENDER_UNIT_FORWARD);
    glUniform2f(mesh->forward_scale, LIGHT_TILES_X / (float)target->width_px,
                LIGHT_TILES_Y / (float)target->height_px);
    /* Negative counts distinguish a texture-backed list from per-draw uniform rows. */
    glUniform1i(mesh->local_count, -(GLint)pass->local_lights.count);
}

void render_forward_deinit(renderer_t *renderer)
{
    assert(renderer);
    struct render_forward *state = renderer->forward;
    if (!state)
        return;
    glDeleteTextures(1, &state->texture);
    free(state);
    renderer->forward = NULL;
}

static void render_forward_select(renderer_t *renderer, GLuint texture)
{
    assert(renderer && texture);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_FORWARD);
    render_bind_texture(renderer, GL_TEXTURE_2D, texture);
}
