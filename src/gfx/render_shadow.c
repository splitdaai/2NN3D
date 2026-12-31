/* render_shadow.c: one depth target, one or several orthographic passes for a directional light. */

#include <assert.h>
#include <string.h>

#include "gl.h"
#include "nn3d/mesh_gpu.h"
#include "render_metrics.h"
#include "render_shadow.h"
#include "render_skin.h"
#include "render_units.h"

enum {
    RENDER_SHADOW_ATLAS_SIDE = 2,
    RENDER_SHADOW_DEPTH_SLOT = 2,
    RENDER_SHADOW_UNIFORM_WIDTH = 4
};
static const float RENDER_SHADOW_HALF = 0.5f;

_Static_assert(SHADOW_MAX_CASCADES == RENDER_SHADOW_ATLAS_SIDE * RENDER_SHADOW_ATLAS_SIDE,
               "One tile per cascade");

static const float RENDER_SHADOW_SLOPE_FACTOR = 3.0f;
static const float RENDER_SHADOW_DEPTH_UNITS = 4.0f;

typedef struct {
    render_bindings_t bindings;
    mat4_t light;
    const draw_entry_t *rigid;
    mat4_t clip;
    const render_shadow_region_t *region;
    uint32_t program;
    bool fitted;
} render_caster_state_t;

/* Fit receiver transforms to a borrowed, validated view. Reject invalid shadow volumes. */
static render_status_t render_shadow_prepare(renderer_t *renderer, const render_pass_t *pass);

/* Allocates a depth-only framebuffer on first use. Caller restores framebuffer bindings. */
static render_status_t render_shadow_ensure_target(renderer_t *renderer, uint32_t size);

/* Use the first slice for receiver coordinates. Other slices differ by a uniform
 * scale and a translation, so no extra per-draw matrices or varyings are needed. */
static void render_shadow_upload_splits(const shadow_fit_t *fit, const render_receiver_t *receiver,
                                        shadow_cfg_t cfg);

/* Update a dirty atlas while preserving both caller framebuffer bindings. */
static render_status_t render_shadow_refresh(renderer_t *renderer, const render_pass_t *pass,
                                              uint32_t size, uint32_t dirty);

/* Redraw only affected tiles. A partial clear must not erase a cached neighbour. */
static void render_shadow_draw_casters(renderer_t *renderer, const render_pass_t *pass,
                                       uint32_t dirty);

/* Preserve clean texels outside the dirty rectangle of the selected tile. */
static void render_shadow_clear(const render_shadow_region_t *region, GLint x, GLint y,
                                GLint side);

/* Cull against the active tile and, on a partial refresh, the old and new coverage. */
static bool render_shadow_intersects(const render_caster_state_t *state, mat4_t clip,
                                      float radius_m, int32_t side);

/* True when a visible caster can contribute to the borrowed update region. */
static bool render_shadow_overlaps(const render_shadow_region_t *region,
                                    render_shadow_region_t bounds);

/* Submit the camera's selected levels of detail, including off-camera casters. */
static void render_shadow_draw_tile(renderer_t *renderer, render_caster_state_t *state,
                                    const render_pass_t *pass);

/* Submit one borrowed queue entry whose posed bounds reach the current tile. */
static void render_shadow_submit(renderer_t *renderer, render_caster_state_t *state,
                                 const render_pass_t *pass, const draw_entry_t *entry);

/* Select the depth program when the next caster changes material class. */
static void render_shadow_select_program(renderer_t *renderer, render_caster_state_t *state,
                                         bool cutout);

/* Restore ordinary rigid clipping before leaving the shared debug line program. */
static void render_shadow_restore_lines(const renderer_t *renderer,
                                        const render_caster_state_t *state);

render_status_t render_shadow_map(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer != NULL && pass != NULL);
    if (pass->env.shadow.strength == 0) {
        renderer->shadow_history.region_mask = 0;
        renderer->shadow_history.revision = 0;
        return RENDER_OK;
    }
    shadow_cfg_t cfg = pass->env.shadow;
    uint32_t tile = shadow_tile_size(cfg);
    if (tile > INT32_MAX / RENDER_SHADOW_ATLAS_SIDE)
        return RENDER_ERR_ARG;
    render_status_t status = render_shadow_prepare(renderer, pass);
    if (status != RENDER_OK)
        return status;
    renderer->shadow_tile_px = (int32_t)tile;
    uint32_t size = cfg.cascades ? tile * RENDER_SHADOW_ATLAS_SIDE : tile;
    uint32_t dirty = render_shadow_tiles(renderer, pass);
    if (dirty)
        status = render_shadow_refresh(renderer, pass, size, dirty);
    if (status == RENDER_OK) {
        /* Meshes and batches share this unit for the entire colour pass. */
        glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_SHADOW);
        render_bind_texture(renderer, GL_TEXTURE_2D, renderer->shadow_depth);
        glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    }
    return status;
}

void render_shadow_cache(render_receiver_t *receiver, shader_t shader)
{
    assert(receiver && shader.program);
    receiver->clip = shader_uniform(shader, "u_shadow_clip");
    receiver->map = shader_uniform(shader, "u_shadow_map");
    receiver->strength = shader_uniform(shader, "u_shadow_strength");
    receiver->splits = shader_uniform(shader, "u_shadow_splits");
    receiver->layers = shader_uniform(shader, "u_shadow_layers");
    receiver->debug = shader_uniform(shader, "u_shadow_debug");
    receiver->transform = shader_uniform(shader, "u_shadow_transform[0]");
    receiver->bias = shader_uniform(shader, "u_shadow_bias");
    receiver->filtered = shader_uniform(shader, "u_shadow_filtered");
}

void render_shadow_bind(const renderer_t *renderer, const render_receiver_t *receiver,
                        shadow_cfg_t cfg)
{
    assert(renderer && receiver);
    glUniform1f(receiver->strength, cfg.strength);
    if (cfg.strength == 0) {
        /* Both samplers may use the complete albedo texture when depth is unused. */
        glUniform1i(receiver->map, RENDER_UNIT_ALBEDO);
        return;
    }
    glUniform1i(receiver->layers, (GLint)cfg.cascades);
    glUniform1i(receiver->debug, cfg.cascades && cfg.debug_cascades);
    glUniform1i(receiver->filtered, cfg.filtered);
    assert(renderer->shadow_tile_px > 0);
    /* Bias represents a fraction of a texel in world space. A cascade has twice
     * the fixed cube's depth for the same width, so its depth increment halves. */
    float bias = cfg.bias * ((float)SHADOW_DEFAULT_SIZE / (float)renderer->shadow_tile_px);
    glUniform1f(receiver->bias, cfg.cascades ? bias * RENDER_SHADOW_HALF : bias);
    if (cfg.cascades)
        render_shadow_upload_splits(&renderer->shadow_fit, receiver, cfg);
    glUniform1i(receiver->map, RENDER_UNIT_SHADOW);
}

void render_shadow_deinit(renderer_t *renderer)
{
    assert(renderer != NULL);
    glDeleteFramebuffers(1, &renderer->shadow_framebuffer);
    glDeleteTextures(1, &renderer->shadow_depth);
    renderer->shadow_framebuffer = 0;
    renderer->shadow_depth = 0;
    renderer->shadow_atlas_px = 0;
    renderer->shadow_history.revision = 0;
}

static render_status_t render_shadow_prepare(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer != NULL && pass != NULL && pass->camera != NULL);
    assert(pass->height_px > 0 && pass->width_px > 0);
    shadow_cfg_t cfg = pass->env.shadow;
    vec3_t light = pass->env.light_dir;
    if (!cfg.cascades) {
        shadow_status_t status = shadow_projection(&renderer->shadow_clip, cfg, light);
        return status == SHADOW_OK ? RENDER_OK : RENDER_ERR_ARG;
    }
    /* camera_view already checked the node generation. Use the original pose instead
     * of inverting the view a second time near a texel boundary. */
    const camera_t *camera = pass->camera;
    shadow_camera_t receiver = {0};
    scene_status_t pose = scene_world(pass->scene, &receiver.world, camera->node.slot);
    if (pose != SCENE_OK)
        return RENDER_ERR_CAMERA;
    float aspect = (float)pass->width_px / (float)pass->height_px;
    camera_status_t lens = camera_frustum(camera, &receiver.lens, aspect);
    if (lens != CAMERA_OK)
        return RENDER_ERR_CAMERA;
    shadow_status_t status = shadow_fit(&renderer->shadow_fit, cfg, light, receiver);
    if (status != SHADOW_OK)
        return RENDER_ERR_ARG;
    renderer->shadow_clip = renderer->shadow_fit.slices[0].clip;
    return RENDER_OK;
}

static render_status_t render_shadow_ensure_target(renderer_t *renderer, uint32_t size)
{
    assert(renderer != NULL);
    assert(size > 0 && size <= INT32_MAX);
    if (renderer->shadow_atlas_px == (int32_t)size)
        return RENDER_OK;
    GLint limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    if (limit <= 0 || size > (uint32_t)limit)
        return RENDER_ERR_ARG;
    if (renderer->shadow_framebuffer)
        render_shadow_deinit(renderer);
    glGenTextures(1, &renderer->shadow_depth);
    glGenFramebuffers(1, &renderer->shadow_framebuffer);
    if (renderer->shadow_depth == 0 || renderer->shadow_framebuffer == 0) {
        render_shadow_deinit(renderer);
        return RENDER_ERR_GL;
    }
    render_bind_texture(renderer, GL_TEXTURE_2D, renderer->shadow_depth);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, (GLsizei)size, (GLsizei)size, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, renderer->shadow_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                           renderer->shadow_depth, 0);
    const GLenum none = GL_NONE;
    glDrawBuffers(1, &none);
    glReadBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        renderer->shadow_atlas_px = (int32_t)size;
        return RENDER_OK;
    }
    render_shadow_deinit(renderer);
    return RENDER_ERR_GL;
}

static void render_shadow_upload_splits(const shadow_fit_t *fit, const render_receiver_t *receiver,
                                        shadow_cfg_t cfg)
{
    assert(fit && receiver && cfg.cascades >= SHADOW_MIN_CASCADES);
    assert(cfg.cascades <= SHADOW_MAX_CASCADES);
    const shadow_slice_t *first = fit->slices;
    float splits[SHADOW_MAX_CASCADES] = {0};
    float map[SHADOW_MAX_CASCADES][RENDER_SHADOW_UNIFORM_WIDTH] = {{0}};
    for (size_t i = 0; i < cfg.cascades; ++i) {
        const shadow_slice_t *s = first + i;
        float scale = first->radius_m / s->radius_m;
        vec3_t center = i ? mat_mul_point(s->clip, first->center) : vec_zero();
        map[i][0] = RENDER_SHADOW_HALF * (center.x + 1 - scale);
        map[i][1] = RENDER_SHADOW_HALF * (center.y + 1 - scale);
        map[i][RENDER_SHADOW_DEPTH_SLOT] = RENDER_SHADOW_HALF * (center.z + 1 - scale);
        map[i][RENDER_SHADOW_UNIFORM_WIDTH - 1] = scale;
        splits[i] = s->far_m;
    }
    /* Inactive lanes cross only past the final split, where shading is disabled. */
    for (size_t i = cfg.cascades; i < SHADOW_MAX_CASCADES; ++i)
        splits[i] = cfg.distance_m;
    glUniform4fv(receiver->splits, 1, splits);
    glUniform4fv(receiver->transform, (GLsizei)cfg.cascades, map[0]);
}

static render_status_t render_shadow_refresh(renderer_t *renderer, const render_pass_t *pass,
                                              uint32_t size, uint32_t dirty)
{
    assert(renderer && pass && size && dirty);
    GLint draw = 0;
    GLint read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    render_status_t status = render_shadow_ensure_target(renderer, size);
    if (status == RENDER_OK)
        render_shadow_draw_casters(renderer, pass, dirty);
    /* Resizing can destroy the old target. Only a completed redraw makes it reusable. */
    renderer->shadow_history.revision = status == RENDER_OK ? pass->env.shadow.cache_revision : 0;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    return status;
}

static void render_shadow_draw_casters(renderer_t *renderer, const render_pass_t *pass,
                                       uint32_t dirty)
{
    assert(renderer && pass && pass->scene);
    uint32_t count = pass->env.shadow.cascades;
    uint32_t layers = count ? count : 1;
    assert(layers <= SHADOW_MAX_CASCADES);
    const render_shadow_history_t *history = &renderer->shadow_history;
    bool partial = history->region_mask || dirty != (1u << layers) - 1;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, renderer->shadow_framebuffer);
    glDepthMask(GL_TRUE);
    if (partial)
        glEnable(GL_SCISSOR_TEST);
    else {
        glDisable(GL_SCISSOR_TEST);
        glClear(GL_DEPTH_BUFFER_BIT);
    }
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(RENDER_SHADOW_SLOPE_FACTOR, RENDER_SHADOW_DEPTH_UNITS);
    render_caster_state_t state = {.fitted = count != 0};
    GLint side = renderer->shadow_tile_px;
    for (uint32_t layer = 0; layer < layers; ++layer) {
        uint32_t bit = 1u << layer;
        if (!(dirty & bit))
            continue;
        state.region = history->region_mask & bit ? &history->regions[layer] : NULL;
        state.light = count ? renderer->shadow_fit.slices[layer].clip : renderer->shadow_clip;
        GLint x = (GLint)(layer % RENDER_SHADOW_ATLAS_SIDE) * side;
        GLint y = (GLint)(layer / RENDER_SHADOW_ATLAS_SIDE) * side;
        glViewport(x, y, side, side);
        if (partial)
            render_shadow_clear(state.region, x, y, side);
        render_shadow_draw_tile(renderer, &state, pass);
    }
    render_shadow_restore_lines(renderer, &state);
    glDisable(GL_POLYGON_OFFSET_FILL);
    if (partial)
        glDisable(GL_SCISSOR_TEST);
}

static void render_shadow_clear(const render_shadow_region_t *region, GLint x, GLint y,
                                GLint side)
{
    assert(side > 0 && x >= 0 && y >= 0);
    if (region) {
        glScissor(x + region->left, y + region->bottom, region->right - region->left,
                  region->top - region->bottom);
    } else {
        glScissor(x, y, side, side);
    }
    glClear(GL_DEPTH_BUFFER_BIT);
}

static bool render_shadow_intersects(const render_caster_state_t *state, mat4_t clip,
                                      float radius_m, int32_t side)
{
    assert(state);
    if (!render_shadow_visible(clip, radius_m, state->fitted))
        return false;
    return !state->region ||
           render_shadow_overlaps(state->region, render_shadow_bounds(clip, radius_m, side));
}

static bool render_shadow_overlaps(const render_shadow_region_t *region,
                                    render_shadow_region_t bounds)
{
    assert(region);
    return bounds.left < region->right && bounds.right > region->left &&
           bounds.bottom < region->top && bounds.top > region->bottom;
}

static void render_shadow_draw_tile(renderer_t *renderer, render_caster_state_t *state,
                                    const render_pass_t *pass)
{
    assert(renderer != NULL && state != NULL && pass != NULL);
    state->rigid = NULL; /* The projection changes at each cascade boundary. */
    for (size_t i = 0; i < renderer->queue.count; i++) {
        const draw_entry_t *entry = &renderer->queue.entries[i];
        if (entry->caster) {
            render_shadow_submit(renderer, state, pass, entry);
        }
    }
}

static void render_shadow_submit(renderer_t *renderer, render_caster_state_t *state,
                                 const render_pass_t *pass, const draw_entry_t *entry)
{
    assert(renderer != NULL && state != NULL && pass != NULL && entry != NULL);
    const scene_t *scene = pass->scene;
    assert(scene != NULL && entry->node < scene->count && entry->caster);
    const scene_node_t *node = &scene->nodes[entry->node];
    bool same = state->rigid &&
        !memcmp(state->rigid->model.m, entry->model.m, sizeof(entry->model.m));
    mat4_t clip = same ? state->clip : mat_mul(state->light, entry->model);
    if (!render_shadow_intersects(state, clip, entry->radius_m, renderer->shadow_tile_px))
        return;
    bool cutout = node->material.blend == SCENE_CUTOUT;
    const render_skin_t *skin = render_skin_at(renderer, pass, entry->node);
#ifdef NN3D_DRAW_TRACE
    state->bindings.kind = RENDER_TRACE_SHADOW;
    state->bindings.node = (nn_ref_t){entry->node, node->generation};
#endif
    state->bindings.repeat = node->detail ? &node->detail->repeat : NULL;
    state->bindings.time_s = pass->time_s;
    if (same && !cutout && !skin) {
        render_submit(renderer, &state->bindings, entry->mesh, texture_empty());
        return;
    }
    state->rigid = cutout || skin ? NULL : entry;
    state->clip = clip;
    render_shadow_select_program(renderer, state, cutout);
    if (cutout) {
        render_bind_skin(renderer->cutout_skinned, renderer->cutout_skin, skin);
        glUniform1f(renderer->cutout_threshold, node->material.cutoff);
    } else {
        render_bind_skin(renderer->line_skinned, renderer->line_skin, skin);
    }
    int32_t mvp = cutout ? renderer->cutout_mvp : renderer->line_mvp;
    glUniformMatrix4fv(mvp, 1, GL_FALSE, clip.m);
    texture_t texture = cutout ? node->texture : texture_empty();
    render_submit(renderer, &state->bindings, entry->mesh, texture);
}

static void render_shadow_select_program(renderer_t *renderer, render_caster_state_t *state,
                                         bool cutout)
{
    assert(renderer != NULL && state != NULL);
    shader_t shader = cutout ? renderer->cutout_shadow : renderer->line;
    if (state->program == shader.program)
        return;
    render_shadow_restore_lines(renderer, state);
    render_bind_program(renderer, shader);
    state->program = shader.program;
    /* A fitted slice limits receivers, never the height of an up-light caster. */
    int32_t clamp = cutout ? renderer->cutout_clamp_near : renderer->line_clamp_near;
    glUniform1i(clamp, state->fitted);
    if (cutout) {
        glUniform1i(renderer->cutout_albedo, RENDER_UNIT_ALBEDO);
    }
}

static void render_shadow_restore_lines(const renderer_t *renderer,
                                        const render_caster_state_t *state)
{
    assert(renderer != NULL && state != NULL);
    if (state->program != renderer->line.program)
        return;
    glUniform1i(renderer->line_skinned, GL_FALSE);
    glUniform1i(renderer->line_clamp_near, GL_FALSE);
}
