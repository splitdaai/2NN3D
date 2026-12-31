/* render_hud.c: submits HUD triangles using the renderer's flat shader and streaming buffer. */

#include <assert.h>
#include <math.h>

#include "gl.h"
#include "nn3d/render.h"
#include "render_metrics.h"

/* Submits a batch using the flat program, restoring the previous depth-test state. */
static void render_submit_hud(renderer_t *renderer, hud_batch_t batch, mat4_t clip, vec3_t color);

render_status_t render_draw_hud_rect(renderer_t *renderer, hud_view_t view, hud_rect_t rect,
                                     vec3_t color)
{
    if (renderer == NULL)
        return RENDER_ERR_ARG;
    mat4_t clip = {0};
    hud_status_t status = hud_make_projection(&clip, view);
    if (status != HUD_OK)
        return RENDER_ERR_ARG;
    hud_batch_t batch = { .vertices = renderer->line_verts, .capacity = RENDER_MAX_LINE_VERTS };
    status = hud_append_rect(&batch, rect);
    if (status != HUD_OK)
        return status == HUD_ERR_LIMIT ? RENDER_ERR_LIMIT : RENDER_ERR_ARG;
    render_submit_hud(renderer, batch, clip, color);
    return RENDER_OK;
}

render_status_t render_draw_hud_text(renderer_t *renderer, hud_view_t view, const char *text,
                                     hud_text_style_t style)
{
    enum { RENDER_BATCH_CHARS = RENDER_MAX_LINE_VERTS / HUD_GLYPH_VERTICES };
    _Static_assert(RENDER_BATCH_CHARS >= 1, "line storage must fit at least one full glyph");
    if (renderer == NULL || text == NULL)
        return RENDER_ERR_ARG;
    mat4_t clip = {0};
    hud_status_t status = hud_make_projection(&clip, view);
    if (status != HUD_OK || !isfinite(style.pixel_size) || style.pixel_size <= 0)
        return RENDER_ERR_ARG;
    size_t length = 0;
    while (length <= HUD_MAX_CHARS && text[length] != '\0')
        length++;
    if (length > HUD_MAX_CHARS)
        return RENDER_ERR_LIMIT;
    for (size_t offset = 0; offset < length; offset += RENDER_BATCH_CHARS) {
        size_t left = length - offset;
        size_t count = left < RENDER_BATCH_CHARS ? left : RENDER_BATCH_CHARS;
        hud_batch_t batch = { .vertices = renderer->line_verts, .capacity = RENDER_MAX_LINE_VERTS };
        status = hud_append_text(&batch, text + offset, count, style);
        if (status != HUD_OK)
            return status == HUD_ERR_LIMIT ? RENDER_ERR_LIMIT : RENDER_ERR_ARG;
        render_submit_hud(renderer, batch, clip, style.color);
        style.x += (float)count * (float)HUD_ADVANCE * style.pixel_size;
    }
    return RENDER_OK;
}

render_status_t render_draw_hud_batch(renderer_t *renderer, hud_view_t view,
                                      const hud_batch_t *batch, vec3_t color)
{
    enum { RENDER_TRIANGLE_VERTS = 3 };
    if (renderer == NULL || batch == NULL || batch->vertices == NULL ||
        batch->count > batch->capacity || batch->count % RENDER_TRIANGLE_VERTS != 0)
        return RENDER_ERR_ARG;
    if (batch->count > INT32_MAX || batch->count > PTRDIFF_MAX / sizeof(*batch->vertices))
        return RENDER_ERR_LIMIT;
    mat4_t clip = {0};
    if (hud_make_projection(&clip, view) != HUD_OK)
        return RENDER_ERR_ARG;
    render_submit_hud(renderer, *batch, clip, color);
    return RENDER_OK;
}

static void render_submit_hud(renderer_t *renderer, hud_batch_t batch, mat4_t clip, vec3_t color)
{
    assert(renderer != NULL && batch.vertices != NULL && batch.count <= batch.capacity);
    if (batch.count == 0)
        return;
    GLboolean depth = glIsEnabled(GL_DEPTH_TEST);
    glDisable(GL_DEPTH_TEST);
    shader_use(renderer->line);
    glUniformMatrix4fv(renderer->line_mvp, 1, GL_FALSE, clip.m);
    glUniform3f(renderer->line_color, color.x, color.y, color.z);
    glBindVertexArray(renderer->line_vao);
    glBindBuffer(GL_ARRAY_BUFFER, renderer->line_vbo);
    size_t bytes = batch.count * sizeof(*batch.vertices);
    render_upload_lines(renderer, batch.vertices, bytes, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)batch.count);
    renderer->stats.hud_draws++;
    renderer->stats.hud_bytes += (uint64_t)bytes;
    if (depth == GL_TRUE)
        glEnable(GL_DEPTH_TEST);
}
