/* Depth-aware temporal accumulation in linear light, before tone mapping or HUD. */
#include <assert.h>

#include "render_metrics.h"
#include "render_post.h"
#include "render_temporal.h"
#include "render_units.h"

enum {
    TEMPORAL_PHASES = 4,
    TEMPORAL_Z = 2,
    TEMPORAL_W = 3,
    TEMPORAL_XX = 0,
    TEMPORAL_YY = MAT_ORDER + 1,
    TEMPORAL_ZX = TEMPORAL_Z * MAT_ORDER,
    TEMPORAL_ZY = TEMPORAL_ZX + 1,
    TEMPORAL_ZZ = TEMPORAL_ZX + TEMPORAL_Z,
    TEMPORAL_WZ = TEMPORAL_W * MAT_ORDER + TEMPORAL_Z
};

/* Rotated grid offsets in clip coordinates multiplied by the viewport size. */
static const float TEMPORAL_OFFSETS[TEMPORAL_PHASES][2] = {
    {-0.75f, -0.25f}, {0.25f, -0.75f}, {0.75f, 0.25f}, {-0.25f, 0.75f}
};

/* History alpha is log2(view depth) over 32 stops. Zero marks uncovered pixels
 * and depths outside that range. Borrow adjacent depth only within one pixel
 * of geometry so jittered silhouettes accumulate against sky. Clamp history
 * to the local colour envelope and attenuate it on rapid shading changes. */
static const char TEMPORAL_FRAGMENT[] =
    "in vec2 v_uv;\n"
    "uniform highp sampler2D u_scene;\n"
    "uniform highp sampler2D u_depth;\n"
    "uniform highp sampler2D u_past;\n"
    "uniform mat4 u_transform;\n"
    "uniform vec4 u_clip;\n"
    "uniform bool u_reuse;\n"
    "out vec4 f_color;\n"
    "float encode_depth(float z) { return 0.5 + log2(z) / 32.0; }\n"
    "void main() {\n"
    "    vec3 current = texture(u_scene, v_uv).rgb;\n"
    "    float depth = texture(u_depth, v_uv).r;\n"
    "    f_color = vec4(current, 0.0);\n"
    "    vec2 step_uv = 1.0 / vec2(textureSize(u_depth, 0));\n"
    "    if (depth >= 1.0) {\n"
    "        vec2 x = vec2(step_uv.x, 0.0), y = vec2(0.0, step_uv.y);\n"
    "        depth = min(textureLod(u_depth,v_uv+x,0.0).r, textureLod(u_depth,v_uv-x,0.0).r);\n"
    "        depth = min(depth, textureLod(u_depth,v_uv+y,0.0).r);\n"
    "        depth = min(depth, textureLod(u_depth,v_uv-y,0.0).r);\n"
    "        if (depth >= 1.0) return;\n"
    "    }\n"
    "    float z = u_clip.w / (depth * 2.0 - 1.0 + u_clip.z);\n"
    "    float code = encode_depth(z);\n"
    "    if (!(code > 0.0 && code < 1.0)) return;\n"
    "    f_color.a = code;\n"
    "    if (!u_reuse) return;\n"
    "    vec2 ray = (v_uv * 2.0 - 1.0) / u_clip.xy;\n"
    "    vec4 old = u_transform * vec4(ray * z, -z, 1.0);\n"
    "    if (old.w <= 0.0 || any(greaterThan(abs(old.xyz), vec3(old.w)))) return;\n"
    "    vec2 uv = old.xy / old.w * 0.5 + 0.5;\n"
    "    ivec2 size = textureSize(u_past, 0);\n"
    "    ivec2 pixel = min(ivec2(uv * vec2(size)), size - 1);\n"
    "    float saved = texelFetch(u_past, pixel, 0).a;\n"
    "    if (saved == 0.0 || abs(saved - encode_depth(old.w)) > 0.0025) return;\n"
    "    vec3 past = textureLod(u_past, uv, 0.0).rgb;\n"
    "    vec3 a = textureLod(u_scene, v_uv + vec2(step_uv.x, 0.0), 0.0).rgb;\n"
    "    vec3 b = textureLod(u_scene, v_uv - vec2(step_uv.x, 0.0), 0.0).rgb;\n"
    "    vec3 c = textureLod(u_scene, v_uv + vec2(0.0, step_uv.y), 0.0).rgb;\n"
    "    vec3 d = textureLod(u_scene, v_uv - vec2(0.0, step_uv.y), 0.0).rgb;\n"
    "    vec3 lo = min(current, min(min(a,b), min(c,d)));\n"
    "    vec3 hi = max(current, max(max(a,b), max(c,d)));\n"
    "    vec3 bounded = clamp(past, lo, hi);\n"
    "    float delta = length(current - bounded) / (1.0 + length(current));\n"
    "    float weight = 0.75 - 0.375 * smoothstep(0.15, 0.7, delta);\n"
    "    f_color.rgb = mix(current, bounded, weight);\n"
    "}\n";

render_status_t render_temporal_init(render_temporal_t *state)
{
    assert(state);
    if (render_post_is_live(&state->resolve))
        return RENDER_OK;
    render_status_t status = render_post_init(&state->resolve, TEMPORAL_FRAGMENT);
    if (status != RENDER_OK)
        return status;
    shader_t shader = state->resolve.shader;
    state->depth = shader_uniform(shader, "u_depth");
    state->past = shader_uniform(shader, "u_past");
    state->transform = shader_uniform(shader, "u_transform");
    state->clip = shader_uniform(shader, "u_clip");
    state->reuse = shader_uniform(shader, "u_reuse");
    return RENDER_OK;
}

mat4_t render_temporal_project(renderer_t *renderer, const render_pass_t *pass, mat4_t view,
                               mat4_t projection)
{
    assert(renderer && pass && pass->camera);
    render_temporal_t *state = &renderer->temporal;
    nn_ref_t camera = pass->camera->node;
    const render_target_t *scene = &renderer->scene_target;
    mat4_t world = mat_identity();
    state->used = state->valid && camera.generation == state->camera.generation &&
                  camera.slot == state->camera.slot && scene->width_px == state->width_px &&
                  scene->height_px == state->height_px &&
                  state->projection.m[TEMPORAL_ZZ] == projection.m[TEMPORAL_ZZ] &&
                  state->projection.m[TEMPORAL_WZ] == projection.m[TEMPORAL_WZ] &&
                  mat_rigid_inverse(&world, view) == MAT_OK;
    state->camera = camera;
    state->width_px = scene->width_px;
    state->height_px = scene->height_px;
    state->reproject = mat_mul(state->previous, world);
    state->previous = mat_mul(projection, view);
    state->projection = projection;
    if (!state->used) {
        state->phase = 0;
        return projection;
    }
    const float *offset = TEMPORAL_OFFSETS[state->phase];
    projection.m[TEMPORAL_ZX] += offset[0] / (float)scene->width_px;
    projection.m[TEMPORAL_ZY] += offset[1] / (float)scene->height_px;
    return projection;
}

uint32_t render_temporal_draw(renderer_t *renderer, uint32_t source)
{
    assert(renderer && source);
    render_temporal_t *state = &renderer->temporal;
    unsigned next = state->phase % RENDER_HISTORY_TARGETS;
    const render_target_t *output = &state->history[next];
    GLuint previous = state->history[1 - next].color;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, output->framebuffer);
    glViewport(0, 0, output->width_px, output->height_px);
    render_bind_program(renderer, state->resolve.shader);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_NORMAL);
    render_bind_texture(renderer, GL_TEXTURE_2D, renderer->scene_target.depth);
    glUniform1i(state->depth, RENDER_UNIT_NORMAL);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_DETAIL);
    render_bind_texture(renderer, GL_TEXTURE_2D, previous);
    glUniform1i(state->past, RENDER_UNIT_DETAIL);
    glUniform1i(state->reuse, state->used);
    const float *m = state->projection.m;
    glUniform4f(state->clip, m[TEMPORAL_XX], m[TEMPORAL_YY], m[TEMPORAL_ZZ], m[TEMPORAL_WZ]);
    glUniformMatrix4fv(state->transform, 1, GL_FALSE, state->reproject.m);
    render_post_draw_triangle(renderer, &state->resolve, source);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_NORMAL);
    render_bind_texture(renderer, GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_DETAIL);
    render_bind_texture(renderer, GL_TEXTURE_2D, 0);
    state->valid = true;
    state->phase = (state->phase + 1) % TEMPORAL_PHASES;
    return output->color;
}
