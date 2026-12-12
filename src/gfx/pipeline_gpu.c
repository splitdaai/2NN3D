#include "gl.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/pipeline.h"
#include "render_metrics.h"
#include "render_post.h"
#include "render_shadow.h"
#include <math.h>
#include <stdlib.h>
#ifdef __EMSCRIPTEN__
#include <emscripten/html5.h>
#endif
static const char vertex[] =
#include "pipe_vertex.inc"
    ;
static const char fragment[] =
#include "pipe_fragment.inc"
    ;
static const char tone[] =
#include "pipe_tone.inc"
    ;
struct pipe_gpu {
    shader_t program;
    render_post_t output;
    render_target_t target;
    GLuint vbo, bones, units[6];
    uint64_t revision;
    size_t uploaded;
    texture_t white;
    bool fp;
    GLint model, vp, lightVP, instanced, rigged, boneSampler, wind, eye, clockSec, fade, albedo,
        zmap, orm, normalMap, emitMap, light, sun, sky, base, emission, fog, opacity, cutoff, bias,
        strength, metal, rough, density, filtered, pbr, mapped, depthOnly, blend;
    GLint curve, exposure, dither;
};
texture_t pipe_texture(const unsigned char *rgba, int width, int height, bool srgb)
{
    texture_t tex = {0};
    if (!rgba || width <= 0 || height <= 0)
        return tex;
    glGenTextures(1, &tex.id);
    glBindTexture(GL_TEXTURE_2D, tex.id);
    glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenerateMipmap(GL_TEXTURE_2D);
    tex.width_px = width;
    tex.height_px = height;
    if (glGetError() != GL_NO_ERROR)
        texture_deinit(&tex);
    return tex;
}
bool pipe_upload(mesh_t *o, const mesh_cpu_t *m, const pipe_extra_t *e)
{
    if (!o || !m || m->vertex_count > INT32_MAX / (sizeof(*e) + sizeof(mesh_vertex_t)) ||
        mesh_upload(o, m))
        return false;
    if (!e)
        return true;
    size_t len = m->vertex_count * sizeof(mesh_vertex_t), bytes = m->vertex_count * sizeof(*e);
    glBindVertexArray(o->vao);
    glBindBuffer(GL_ARRAY_BUFFER, o->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(len + bytes), NULL, GL_STATIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)len, m->vertices);
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)len, (GLsizeiptr)bytes, e);
    for (GLuint i = 0; i < 3; i++) {
        glEnableVertexAttribArray(3 + i);
        glVertexAttribPointer(3 + i, 4, GL_FLOAT, GL_FALSE, sizeof(*e),
                              (void *)(len + i * sizeof(pipe_vec4_t)));
    }
    glBindVertexArray(0);
    if (glGetError() != GL_NO_ERROR) {
        mesh_deinit(o);
        return false;
    }
    return true;
}
void pipeline_deinit(pipeline_t *p)
{
    if (!p || !p->gpu)
        return;
    pipe_gpu_t *g = p->gpu;
    render_target_deinit(&g->target);
    render_post_deinit(&g->output);
    shader_deinit(&g->program);
    texture_deinit(&g->white);
    glDeleteBuffers(1, &g->vbo);
    glDeleteTextures(1, &g->bones);
    free(g);
    p->gpu = NULL;
}
render_status_t pipeline_init(pipeline_t *p)
{
    if (!p || p->gpu)
        return RENDER_ERR_ARG;
    pipe_gpu_t *g = p->gpu = calloc(1, sizeof(*g));
    if (!g)
        return RENDER_ERR_LIMIT;
    if (shader_build(&g->program, vertex, fragment) || render_post_init(&g->output, tone)) {
        pipeline_deinit(p);
        return RENDER_ERR_SHADER;
    }
    g->model = shader_uniform(g->program, "model");
    g->vp = shader_uniform(g->program, "vp");
    g->lightVP = shader_uniform(g->program, "lightVP");
    g->instanced = shader_uniform(g->program, "instanced");
    g->rigged = shader_uniform(g->program, "rigged");
    g->boneSampler = shader_uniform(g->program, "bones");
    g->wind = shader_uniform(g->program, "wind");
    g->eye = shader_uniform(g->program, "eye");
    g->clockSec = shader_uniform(g->program, "clockSec");
    g->fade = shader_uniform(g->program, "fade");
    g->albedo = shader_uniform(g->program, "albedo");
    g->zmap = shader_uniform(g->program, "zmap");
    g->orm = shader_uniform(g->program, "orm");
    g->normalMap = shader_uniform(g->program, "normalMap");
    g->emitMap = shader_uniform(g->program, "emitMap");
    g->light = shader_uniform(g->program, "light");
    g->sun = shader_uniform(g->program, "sun");
    g->sky = shader_uniform(g->program, "sky");
    g->base = shader_uniform(g->program, "base");
    g->emission = shader_uniform(g->program, "emission");
    g->fog = shader_uniform(g->program, "fog");
    g->opacity = shader_uniform(g->program, "opacity");
    g->cutoff = shader_uniform(g->program, "cutoff");
    g->bias = shader_uniform(g->program, "bias");
    g->strength = shader_uniform(g->program, "strength");
    g->metal = shader_uniform(g->program, "metal");
    g->rough = shader_uniform(g->program, "rough");
    g->density = shader_uniform(g->program, "density");
    g->filtered = shader_uniform(g->program, "filtered");
    g->pbr = shader_uniform(g->program, "pbr");
    g->mapped = shader_uniform(g->program, "mapped");
    g->depthOnly = shader_uniform(g->program, "depthOnly");
    g->blend = shader_uniform(g->program, "blend");
    g->curve = shader_uniform(g->output.shader, "curve");
    g->exposure = shader_uniform(g->output.shader, "exposure");
    g->dither = shader_uniform(g->output.shader, "dither");
    GLint units = 0, size = 0;
    glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &units);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
    if (units < 1 || size < PIPE_JOINTS) {
        pipeline_deinit(p);
        return RENDER_ERR_LIMIT;
    }
    g->fp = true;
#ifdef __EMSCRIPTEN__
    g->fp = emscripten_webgl_enable_extension(emscripten_webgl_get_current_context(),
                                              "EXT_color_buffer_float") != 0;
#endif
    const unsigned char white[4] = {255, 255, 255, 255};
    g->white = pipe_texture(white, 1, 1, false);
    glGenBuffers(1, &g->vbo);
    glGenTextures(1, &g->bones);
    glBindTexture(GL_TEXTURE_2D, g->bones);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, PIPE_JOINTS, 0, GL_RGBA, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p->sun = vec_make(1, 1, 1);
    p->sky = vec_make(.16f, .16f, .16f);
    p->intensity = 1;
    p->exposure = 1;
    if (!g->white.id || glGetError() != GL_NO_ERROR) {
        pipeline_deinit(p);
        return RENDER_ERR_GL;
    }
    return RENDER_OK;
}
static bool begin_target(renderer_t *r, pipeline_t *p, const render_pass_t *pass)
{
    pipe_gpu_t *g = p->gpu;
    render_target_t *a = &g->target;
    int w = pass->width_px, h = pass->height_px;
    bool fp = p->hdr && g->fp && !p->force_ldr;
    if (a->width_px == w && a->height_px == h && fp == p->float_target) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, a->framebuffer);
        return true;
    }
    render_target_deinit(a);
    glGenFramebuffers(1, &a->framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, a->framebuffer);
    glGenTextures(1, &a->color);
    render_bind_texture(r, GL_TEXTURE_2D, a->color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenRenderbuffers(1, &a->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, a->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, a->depth);
    for (;;) {
        glTexImage2D(GL_TEXTURE_2D, 0, fp ? GL_RGBA16F : GL_RGBA8, w, h, 0, GL_RGBA,
                     fp ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, NULL);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, a->color,
                               0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
            break;
        if (!fp) {
            render_target_deinit(a);
            return false;
        }
        fp = false;
        g->fp = false;
    }
    a->width_px = w;
    a->height_px = h;
    p->float_target = fp;
    return true;
}
static void v3(GLint u, vec3_t v) { glUniform3f(u, v.x, v.y, v.z); }
static void matrix(GLint u, mat4_t m) { glUniformMatrix4fv(u, 1, GL_FALSE, m.m); }
static void bind_map(renderer_t *r, pipe_gpu_t *g, unsigned slot, GLuint tex)
{
    if (!tex)
        tex = g->white.id;
    if (g->units[slot] != tex) {
        glActiveTexture(GL_TEXTURE0 + slot);
        render_bind_texture(r, GL_TEXTURE_2D, tex);
        g->units[slot] = tex;
    }
}
static void material(renderer_t *r, pipe_gpu_t *g, pipe_surface_t a, texture_t tex,
                     scene_material_t m)
{
    bind_map(r, g, 0, tex.id);
    bind_map(r, g, 1, a.packed.id);
    bind_map(r, g, 2, a.normal.id);
    bind_map(r, g, 3, a.emissive.id);
    glUniform1i(g->pbr, a.pbr);
    glUniform1i(g->mapped, a.normal.id != 0);
    glUniform1f(g->metal, a.metallic);
    glUniform1f(g->rough, a.roughness);
    v3(g->emission, vec_scale(a.emission, a.emissive_strength));
    v3(g->base, m.tint);
    glUniform1f(g->density, m.fog_per_m);
    glUniform1i(g->blend, a.blend == PIPE_BLEND);
    glUniform1f(g->opacity, a.opacity);
    glUniform1f(g->cutoff, a.blend == PIPE_CUTOUT ? a.cutoff : 0);
}
static void draw_batches(renderer_t *r, pipeline_t *p, vec3_t eye, mat4_t vp)
{
    pipe_gpu_t *g = p->gpu;
    glUniform1i(g->rigged, 0);
    glUniform1i(g->instanced, 1);
    v3(g->wind, vec_scale(p->wind_dir, p->wind_strength));
    glUniform1f(g->clockSec, p->wind_time);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    for (size_t i = 0; i < p->batch_count; i++) {
        const pipe_batch_t *b = p->batches + i;
        if (!b->revision || b->revision != g->revision || b->count != g->uploaded) {
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(b->count * sizeof(pipe_instance_t)),
                         b->instances, b->revision ? GL_STATIC_DRAW : GL_STREAM_DRAW);
            g->revision = b->revision;
            g->uploaded = b->count;
        }
        glBindVertexArray(b->mesh.vao);
        material(r, g, (pipe_surface_t){.blend = PIPE_CUTOUT, .cutoff = .45f}, b->texture,
                 (scene_material_t){{1, 1, 1}, .018f});
        glUniform1f(g->fade, b->distance);
        for (size_t j = 0; j < b->cell_count; j++) {
            pipe_cell_t c = b->cells[j];
            float extent = c.radius + b->mesh.radius_m +
                           vec_length(p->wind_dir) * fabsf(p->wind_strength) * b->mesh.radius_m *
                               b->mesh.radius_m;
            if (!c.count || !pipe_visible(vp, eye, c.center, extent, b->distance))
                continue;
            for (unsigned k = 0; k < 2; k++) {
                glEnableVertexAttribArray(6 + k);
                glVertexAttribPointer(
                    6 + k, 4, GL_FLOAT, GL_FALSE, sizeof(pipe_instance_t),
                    (void *)(c.first * sizeof(pipe_instance_t) + k * sizeof(pipe_vec4_t)));
                glVertexAttribDivisor(6 + k, 1);
            }
            glDrawElementsInstanced(GL_TRIANGLES, b->mesh.index_count, GL_UNSIGNED_INT, NULL,
                                    (GLsizei)c.count);
            p->instances += c.count;
            p->cells++;
            r->stats.draw_calls++;
            r->stats.triangles += c.count * (size_t)b->mesh.index_count / 3;
        }
        for (unsigned k = 6; k < 8; k++) {
            glVertexAttribDivisor(k, 0);
            glDisableVertexAttribArray(k);
        }
    }
    glBindVertexArray(0);
    glUniform1i(g->instanced, 0);
}
static void draw_list(renderer_t *r, const render_pass_t *pass, pipeline_t *p, mat4_t vp,
                      mat4_t view, vec3_t eye, float focal, bool depth)
{
    pipe_gpu_t *g = p->gpu;
    pipe_key_t keys[SCENE_MAX_NODES];
    size_t count = 0;
    mesh_t selected[SCENE_MAX_NODES];
    for (size_t i = 0; i < pass->scene->count; i++) {
        const scene_node_t *n = pass->scene->nodes + i;
        pipe_item_t *a = p->items + i;
        if (!n->occupied || !n->visible || !mesh_is_live(n->mesh))
            continue;
        if (depth && (a->surface.blend == PIPE_BLEND || a->surface.no_shadow))
            continue;
        vec3_t center = mat_translation(n->world);
        float z = -mat_mul_point(view, center).z;
        float radius = fmaxf(n->mesh.radius_m, a->animated_radius);
        for (unsigned k = 1; k < a->count && k < PIPE_LEVELS; k++)
            radius = fmaxf(radius, a->lod[k - 1].radius_m);
        if (!a->bone_count || a->animated_radius > 0) {
            if (!mat_is_sphere_visible(mat_mul(vp, n->world), radius))
                continue;
            /* Bound the largest eigenvalue of A^T A with its maximum row sum.
             * Exact for orthogonal axes, conservative even under parent shear. */
            float norm = 0;
            for (unsigned j = 0; j < 3; j++) {
                float sum = 0;
                for (unsigned k = 0; k < 3; k++) {
                    float dot = 0;
                    for (unsigned u = 0; u < 3; u++)
                        dot += n->world.m[j * 4 + u] * n->world.m[k * 4 + u];
                    sum += fabsf(dot);
                }
                norm = fmaxf(norm, sum);
            }
            radius *= sqrtf(norm);
            if (!depth && a->max_distance > 0 &&
                vec_length(vec_sub(eye, center)) > a->max_distance + radius)
                continue;
        } else
            radius = INFINITY;
        float px = pipe_pixels(radius, z, focal);
        if (!depth && px < a->min_pixels)
            continue;
        unsigned level = depth ? 0 : pipe_lod(a, px);
        selected[i] = level ? a->lod[level - 1] : n->mesh;
        if (!mesh_is_live(selected[i]))
            selected[i] = n->mesh;
        keys[count++] =
            (pipe_key_t){i, n->texture.id, selected[i].vao, z, a->surface.blend == PIPE_BLEND};
    }
    pipe_sort(keys, count);
    matrix(g->vp, vp);
    glUniform1i(g->depthOnly, depth);
    glUniform1i(g->instanced, 0);
    bool blending = false;
    for (size_t j = 0; j < count; j++) {
        if (keys[j].blend && !blending) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            blending = true;
        }
        size_t k = keys[j].slot;
        const scene_node_t *n = pass->scene->nodes + k;
        pipe_item_t *a = p->items + k;
        matrix(g->model, n->world);
        glUniform1i(g->rigged, a->bone_count != 0);
        if (a->bone_count) {
            glActiveTexture(GL_TEXTURE5);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, (GLsizei)a->bone_count, GL_RGBA, GL_FLOAT,
                            a->bones);
        }
        material(r, g, a->surface, n->texture, n->material);
        mesh_draw(selected[k]);
        render_count_mesh(r, selected[k]);
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}
render_status_t pipeline_draw(renderer_t *r, const render_pass_t *pass, pipeline_t *p)
{
    if (!p || !p->gpu || !r || !pass || !pass->scene || !pass->camera || pass->sky ||
        pass->draw_colliders || (p->batch_count && !p->batches))
        return RENDER_ERR_ARG;
    for (size_t i = 0; i < pass->scene->count; i++)
        if (p->items[i].bone_count > PIPE_JOINTS || (p->items[i].bone_count && !p->items[i].bones))
            return RENDER_ERR_LIMIT;
    for (size_t i = 0; i < p->batch_count; i++) {
        const pipe_batch_t *b = p->batches + i;
        if (!b->cells || !b->instances || b->count > INT32_MAX / sizeof(pipe_instance_t) ||
            !mesh_is_live(b->mesh))
            return RENDER_ERR_ARG;
        for (size_t j = 0; j < b->cell_count; j++)
            if (b->cells[j].first > b->count || b->cells[j].count > b->count - b->cells[j].first)
                return RENDER_ERR_LIMIT;
    }
    pipe_gpu_t *g = p->gpu;
    mat4_t view, proj, inv;
    if (camera_view(pass->camera, pass->scene, &view) || mat_rigid_inverse(&inv, view) ||
        camera_projection(pass->camera, &proj, (float)pass->width_px / (float)pass->height_px))
        return RENDER_ERR_CAMERA;
    mat4_t vp = mat_mul(proj, view);
    vec3_t eye = mat_translation(inv);
    float focal = .5f * (float)pass->height_px * proj.m[5];
    shadow_cfg_t cfg = pass->env.shadow;
    if (cfg.strength != 0 && shadow_projection(&r->shadow_clip, cfg, pass->env.light_dir))
        return RENDER_ERR_ARG;
    GLint dest = 0, read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dest);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    render_status_t status = RENDER_ERR_GL;
    p->cells = p->instances = 0;
    glActiveTexture(GL_TEXTURE0);
    if (cfg.strength != 0 && render_shadow_target(r))
        goto done;
    if (!begin_target(r, p, pass))
        goto done;
    for (unsigned i = 0; i < 6; i++)
        g->units[i] = 0;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    render_bind_program(r, g->program);
    glUniform1i(g->albedo, 0);
    glUniform1i(g->orm, 1);
    glUniform1i(g->normalMap, 2);
    glUniform1i(g->emitMap, 3);
    glUniform1i(g->zmap, 4);
    glUniform1i(g->boneSampler, 5);
    bind_map(r, g, 5, g->bones);
    bind_map(r, g, 4, 0);
    v3(g->eye, eye);
    v3(g->light, vec_scale(vec_normalize(pass->env.light_dir), -1));
    v3(g->sky, p->sky);
    v3(g->sun, vec_scale(p->sun, p->intensity));
    v3(g->fog, pass->env.fog_color);
    matrix(g->lightVP, r->shadow_clip);
    glUniform1f(g->bias, cfg.bias);
    glUniform1f(g->strength, cfg.strength);
    glUniform1i(g->filtered, p->filtered);
    if (cfg.strength != 0) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r->shadow_framebuffer);
        glViewport(0, 0, 1024, 1024);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1, 2);
        draw_list(r, pass, p, r->shadow_clip, view, eye, focal, true);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g->target.framebuffer);
        bind_map(r, g, 4, r->shadow_depth);
    }
    glViewport(0, 0, pass->width_px, pass->height_px);
    vec3_t c = pass->env.clear_color;
    glClearColor(c.x, c.y, c.z, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    matrix(g->vp, vp);
    glUniform1i(g->depthOnly, 0);
    if (p->batch_count)
        draw_batches(r, p, eye, vp);
    draw_list(r, pass, p, vp, view, eye, focal, false);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)dest);
    GLint output = dest;
    if (pass->post) {
        status = render_target_begin(r, &dest, pass);
        if (status)
            goto done;
        output = (GLint)r->post_target.framebuffer;
    }
    render_bind_program(r, g->output.shader);
    glUniform1f(g->exposure, p->exposure);
    glUniform1i(g->curve, (GLint)p->curve);
    glUniform1i(g->dither, p->dither);
    render_target_t saved = r->post_target;
    r->post_target = g->target;
    render_post_present(r, &g->output, output);
    r->post_target = saved;
    if (pass->post)
        render_post_present(r, pass->post, dest);
    status = glGetError() == GL_NO_ERROR ? RENDER_OK : RENDER_ERR_GL;
done:
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)dest);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    p->binds = (size_t)r->stats.texture_binds;
    return status;
}
