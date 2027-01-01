/* Per-pixel rigid motion from consecutive presentation poses of the main view. */
#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "render_metrics.h"
#include "render_motion.h"

enum { MOTION_NAMES = 2, MOTION_COMPONENTS = 4 };

/* Match GLSL_MESH_VERT exactly for the shared depth comparison. */
static const char MOTION_VERTEX[] =
    "invariant gl_Position;\n"
    "in vec3 a_position;\n"
    "uniform mat4 u_mvp, u_before;\n"
    "out vec4 v_before;\n"
    "void main() {\n"
    "    vec4 position = vec4(a_position, 1.0);\n"
    "    gl_Position = u_mvp * position;\n"
    "    v_before = u_before * position;\n"
    "}\n";

/* Leave zero for camera reprojection. Mark discontinuities with one. Two stores
 * signed UV displacement and previous log depth, quantized only after division. */
static const char MOTION_FRAGMENT[] =
    "in vec4 v_before;\n"
    "uniform vec4 u_viewport;\n"
    "out highp uvec4 f_motion;\n"
    "void main() {\n"
    "    f_motion = uvec4(0u,0u,0u,1u);\n"
    "    if (!(v_before.w > 0.0 && all(lessThanEqual(abs(v_before.xyz),\n"
    "                                             vec3(v_before.w))))) return;\n"
    "    vec2 old = v_before.xy / v_before.w * 0.5 + 0.5;\n"
    "    vec2 here = gl_FragCoord.xy * u_viewport.xy + u_viewport.zw;\n"
    "    vec2 delta = old - here;\n"
    "    float code = 0.5 + log2(v_before.w) / 32.0;\n"
    "    if (code <= 0.0 || code >= 1.0 || any(greaterThan(abs(delta),vec2(1)))) return;\n"
    "    f_motion = uvec4(vec3(delta * 0.5 + 0.5, code) * 65535.0 + 0.5, 2u);\n"
    "}\n";

/* Attach the scene's sampleable depth read-only during the motion pass. */
static bool render_motion_attach(renderer_t *renderer, render_target_t *target);

/* Defer velocity work until the first draw requiring object reprojection. */
static void render_motion_begin(renderer_t *renderer);

/* Remember a submitted pose, drawing only when camera reprojection is insufficient. */
static void render_motion_node(renderer_t *renderer, const scene_t *scene, mat4_t view_proj,
                                const draw_entry_t *entry);

/* True when the borrowed poses differ by at most interpolation roundoff. */
static bool render_motion_is_still(const mat4_t *former, const mat4_t *current);

render_status_t render_motion_init(render_temporal_t *state)
{
    assert(state);
    if (state->motion)
        return RENDER_OK;
    render_motion_t *motion = calloc(1, sizeof(*motion));
    if (!motion)
        return RENDER_ERR_LIMIT;
    shader_status_t status = shader_build(&motion->shader, MOTION_VERTEX, MOTION_FRAGMENT);
    if (status != SHADER_OK) {
        free(motion);
        return RENDER_ERR_SHADER;
    }
    motion->current = shader_uniform(motion->shader, "u_mvp");
    motion->before = shader_uniform(motion->shader, "u_before");
    motion->viewport = shader_uniform(motion->shader, "u_viewport");
    state->motion = motion;
    return RENDER_OK;
}

render_status_t render_motion_fit(renderer_t *renderer, const scene_t *scene)
{
    assert(renderer && scene && renderer->temporal.motion);
    render_motion_t *motion = renderer->temporal.motion;
    const render_target_t *source = &renderer->scene_target;
    assert(source->depth_texture && source->depth);
    render_target_t *target = &motion->target;
    if (motion->scene != (uintptr_t)scene)
        renderer->temporal.valid = false;
    motion->scene = (uintptr_t)scene;
    if (target->depth == source->depth && target->width_px == source->width_px &&
        target->height_px == source->height_px)
        return RENDER_OK;
    render_motion_release(renderer);
    renderer->temporal.valid = false;
    target->depth = source->depth;
    target->width_px = source->width_px;
    target->height_px = source->height_px;
    glGenFramebuffers(1, &target->framebuffer);
    glGenTextures(1, &target->color);
    if (!target->framebuffer || !target->color || !render_motion_attach(renderer, target)) {
        glDeleteFramebuffers(1, &target->framebuffer);
        glDeleteTextures(1, &target->color);
        *target = (render_target_t){0};
        return RENDER_ERR_GL;
    }
    renderer->target_objects += MOTION_NAMES;
    return RENDER_OK;
}

void render_motion_draw(renderer_t *renderer, const render_pass_t *pass, mat4_t view_proj)
{
    assert(renderer && pass && pass->motion_vectors);
    render_motion_t *motion = renderer->temporal.motion;
    ++motion->frame;
    motion->active = false;
    const draw_queue_t *queue = &renderer->queue;
    const scene_t *scene = pass->scene;
    size_t visible = 0;
    bool tracked = !pass->batch_count && !pass->crowd_count &&
                   !pass->draw_colliders && !pass->particles;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->visible)
            continue;
        const scene_node_t *node = &scene->nodes[entry->node];
        if (queue->skin_by_slot[entry->node] || node->material.blend != SCENE_OPAQUE) {
            tracked = false;
            continue;
        }
        /* Animated copies move in the vertex shader without changing the node pose. */
        if (node->detail && node->detail->repeat.count &&
            node->detail->repeat.speed_rad_s != 0 && pass->time_s != motion->time_s)
            motion->still = false;
        ++visible;
        render_motion_node(renderer, scene, view_proj, entry);
    }
    /* A disappearing node has no velocity draw, so count the set as well
     * as checking each currently visible pose against the previous frame. */
    motion->still = motion->still && tracked && motion->visible == visible;
    motion->time_s = pass->time_s;
    motion->visible = tracked ? visible : SIZE_MAX;
    if (!motion->still)
        motion->still_frames = 0;
    if (!motion->active)
        return;
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, renderer->scene_target.framebuffer);
}

void render_motion_release(renderer_t *renderer)
{
    assert(renderer && renderer->temporal.motion);
    render_motion_t *motion = renderer->temporal.motion;
    render_target_t *target = &motion->target;
    if (!target->framebuffer)
        return;
    assert(renderer->target_objects >= MOTION_NAMES);
    motion->active = false;
    motion->still = false;
    renderer->target_objects -= MOTION_NAMES;
    glDeleteFramebuffers(1, &target->framebuffer);
    glDeleteTextures(1, &target->color);
    *target = (render_target_t){0};
    renderer->temporal.valid = false;
}

void render_motion_deinit(renderer_t *renderer)
{
    assert(renderer);
    render_motion_t *motion = renderer->temporal.motion;
    if (!motion)
        return;
    render_motion_release(renderer);
    render_post_deinit(&motion->resolve);
    shader_deinit(&motion->shader);
    free(motion);
    renderer->temporal.motion = NULL;
}

static bool render_motion_attach(renderer_t *renderer, render_target_t *target)
{
    assert(renderer && target && target->color && target->depth);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target->framebuffer);
    render_bind_texture(renderer, GL_TEXTURE_2D, target->color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16UI, target->width_px, target->height_px, 0,
                 GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, NULL);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           target->color, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                           target->depth, 0);
    return glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

static void render_motion_begin(renderer_t *renderer)
{
    assert(renderer && renderer->temporal.motion);
    render_motion_t *motion = renderer->temporal.motion;
    const render_target_t *target = &motion->target;
    assert(target->depth == renderer->scene_target.depth);
    motion->active = true;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target->framebuffer);
    const GLuint empty[MOTION_COMPONENTS] = {0};
    glClearBufferuiv(GL_COLOR, 0, empty);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_EQUAL);
    render_bind_program(renderer, motion->shader);
    glUniform4f(motion->viewport, 1.0f / (float)target->width_px,
                1.0f / (float)target->height_px, motion->offset_x, motion->offset_y);
}

static void render_motion_node(renderer_t *renderer, const scene_t *scene, mat4_t view_proj,
                                const draw_entry_t *entry)
{
    assert(renderer && scene && entry && entry->node < scene->count);
    const scene_node_t *node = &scene->nodes[entry->node];
    const render_temporal_t *state = &renderer->temporal;
    render_motion_t *motion = state->motion;
    render_motion_pose_t *pose = &motion->poses[entry->node];
    bool valid = pose->frame + 1 == motion->frame && pose->generation == node->generation &&
                 pose->vao == entry->mesh.vao &&
                 pose->vertex_revision == entry->mesh.vertex_revision;
    pose->frame = motion->frame;
    if (valid && !memcmp(pose->model.m, entry->model.m, sizeof(pose->model.m)))
        return;
    motion->still = motion->still && valid && render_motion_is_still(&pose->model, &entry->model);
    mat4_t before = valid ? mat_mul(motion->previous, pose->model) : (mat4_t){0};
    pose->generation = node->generation;
    pose->vao = entry->mesh.vao;
    pose->vertex_revision = entry->mesh.vertex_revision;
    pose->model = entry->model;
    if (!state->used)
        return;
    if (!motion->active)
        render_motion_begin(renderer);
    mat4_t current = mat_mul(view_proj, entry->model);
    glUniformMatrix4fv(motion->current, 1, GL_FALSE, current.m);
    glUniformMatrix4fv(motion->before, 1, GL_FALSE, before.m);
    render_bindings_t bindings = {0};
#ifdef NN3D_DRAW_TRACE
    render_bind_trace(&bindings, scene, entry->node, RENDER_TRACE_MOTION);
#endif
    render_submit(renderer, &bindings, entry->mesh, (texture_t){0});
}

static bool render_motion_is_still(const mat4_t *former, const mat4_t *current)
{
    assert(former && current);
    /* Identical poses can differ by a rounding step after interpolation. */
    for (size_t i = 0; i < MAT_FLOATS; ++i) {
        if (fabsf(former->m[i] - current->m[i]) > FLT_EPSILON)
            return false;
    }
    return true;
}
