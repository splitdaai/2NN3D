/* Depth-aware temporal accumulation in linear light, before tone mapping or HUD. */
#include <assert.h>
#include <string.h>

#include "render_metrics.h"
#include "render_motion.h"
#include "render_post.h"
#include "render_temporal.h"
#include "render_units.h"

enum {
    TEMPORAL_PHASES = 4,
    SUPERSAMPLE_PHASES = 16,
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

/* Stratify both axes into sixteen strips and visit each 4 by 4 cell once.
 * Phase one follows the centred reset. Opposite pairs keep the mean centred. */
static const float SUPERSAMPLE_OFFSETS[SUPERSAMPLE_PHASES][2] = {
    { 0.5625f,  0.0625f}, {-0.3125f, -0.8125f}, { 0.3125f,  0.8125f}, {-0.9375f,  0.1875f},
    { 0.9375f, -0.1875f}, {-0.4375f,  0.4375f}, { 0.4375f, -0.4375f}, {-0.6875f, -0.5625f},
    { 0.6875f,  0.5625f}, {-0.1875f, -0.3125f}, { 0.1875f,  0.3125f}, {-0.8125f,  0.9375f},
    { 0.8125f, -0.9375f}, {-0.0625f,  0.6875f}, { 0.0625f, -0.6875f}, {-0.5625f, -0.0625f}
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
    "#ifdef OBJECT_MOTION\n"
    "uniform highp usampler2D u_velocity;\n"
    "#endif\n"
    "uniform mat4 u_transform;\n"
    "uniform vec4 u_clip;\n"
    /* Negative discards history, zero selects the ordinary filter and positive
     * values supply its replacement weight at stationary pixels. */
    "uniform float u_reuse;\n"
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
    "    if (u_reuse < 0.0) return;\n"
    "    vec2 uv;\n"
    "    float expected;\n"
    "#ifdef OBJECT_MOTION\n"
    "    highp uvec4 motion = textureLod(u_velocity, v_uv, 0.0);\n"
    "    if (motion.w == 1u) return;\n"
    "    if (motion.w == 2u) {\n"
    "        uv = v_uv + vec2(motion.xy) * (2.0 / 65535.0) - 1.0;\n"
    "        if (any(lessThan(uv, vec2(0))) || any(greaterThan(uv, vec2(1)))) return;\n"
    "        expected = float(motion.z) / 65535.0;\n"
    "    } else\n"
    "#endif\n"
    "    {\n"
    "        vec2 ray = (v_uv * 2.0 - 1.0) / u_clip.xy;\n"
    "        vec4 old = u_transform * vec4(ray * z, -z, 1.0);\n"
    "        if (old.w <= 0.0 || any(greaterThan(abs(old.xyz), vec3(old.w)))) return;\n"
    "        uv = old.xy / old.w * 0.5 + 0.5;\n"
    "        expected = encode_depth(old.w);\n"
    "    }\n"
    "    ivec2 size = textureSize(u_past, 0);\n"
    "    ivec2 pixel = min(ivec2(uv * vec2(size)), size - 1);\n"
    "    float saved = texelFetch(u_past, pixel, 0).a;\n"
    "    if (saved == 0.0 || abs(saved - expected) > 0.0025) return;\n"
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
    "    if (u_reuse > 0.0) {\n"
    "        float travel = length((uv - v_uv) * vec2(size));\n"
    "        weight = mix(u_reuse, weight, smoothstep(0.0, 0.75, travel));\n"
    "    }\n"
    "    f_color.rgb = mix(current, bounded, weight);\n"
    "}\n";

/* Link a resolve variant once, caching all locations in its own context. */
static render_status_t render_temporal_link(render_post_t *resolve,
                                             render_temporal_inputs_t *inputs,
                                             const char *fragment);

/* Bind a temporal input or detach it after sampling, without retaining a scene target. */
static void render_temporal_texture(renderer_t *renderer, int32_t sampler, GLint unit,
                                     GLuint texture);

/* Advance the borrowed view's capped history count to compute its stationary blend. */
static float render_temporal_weight(render_temporal_t *state);

render_status_t render_temporal_init(render_temporal_t *state, bool vectors)
{
    assert(state);
    render_status_t status = render_temporal_link(&state->resolve, &state->inputs,
                                                  TEMPORAL_FRAGMENT);
    if (status != RENDER_OK || !vectors)
        return status;
    status = render_motion_init(state);
    if (status != RENDER_OK)
        return status;
    render_motion_t *motion = state->motion;
    if (render_post_is_live(&motion->resolve))
        return RENDER_OK;
    static const char prefix[] = "#define OBJECT_MOTION\n";
    char source[sizeof(prefix) - 1 + sizeof(TEMPORAL_FRAGMENT)] = {0};
    memcpy(source, prefix, sizeof(prefix) - 1);
    memcpy(source + sizeof(prefix) - 1, TEMPORAL_FRAGMENT, sizeof(TEMPORAL_FRAGMENT));
    return render_temporal_link(&motion->resolve, &motion->inputs, source);
}

mat4_t render_temporal_project(renderer_t *renderer, const render_pass_t *pass, mat4_t view,
                               mat4_t projection)
{
    assert(renderer && pass && pass->camera);
    render_temporal_t *state = &renderer->temporal;
    nn_ref_t camera = pass->camera->node;
    const render_target_t *scene = &renderer->scene_target;
    mat4_t world = mat_identity();
    state->used = state->valid && state->supersample == pass->supersample &&
                  camera.generation == state->camera.generation &&
                  camera.slot == state->camera.slot && scene->width_px == state->width_px &&
                  scene->height_px == state->height_px &&
                  state->projection.m[TEMPORAL_ZZ] == projection.m[TEMPORAL_ZZ] &&
                  state->projection.m[TEMPORAL_WZ] == projection.m[TEMPORAL_WZ] &&
                  mat_rigid_inverse(&world, view) == MAT_OK;
    state->camera = camera;
    state->width_px = scene->width_px;
    state->height_px = scene->height_px;
    state->reproject = mat_mul(state->previous, world);
    state->supersample = pass->supersample;
    if (!state->used)
        state->phase = 0;
    const float *offset = state->supersample ? SUPERSAMPLE_OFFSETS[state->phase]
                                             : TEMPORAL_OFFSETS[state->phase];
    if (pass->motion_vectors) {
        render_motion_t *motion = state->motion;
        motion->previous = state->previous;
        motion->offset_x = offset[0] * 0.5f / (float)scene->width_px;
        motion->offset_y = offset[1] * 0.5f / (float)scene->height_px;
    }
    state->previous = mat_mul(projection, view);
    state->projection = projection;
    if (!state->used)
        return projection;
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
    const render_motion_t *motion = state->motion;
    bool vectors = motion && motion->active;
    const render_post_t *program = vectors ? &motion->resolve : &state->resolve;
    const render_temporal_inputs_t *inputs = vectors ? &motion->inputs : &state->inputs;
    render_bind_program(renderer, program->shader);
    render_temporal_texture(renderer, inputs->depth, RENDER_UNIT_NORMAL,
                            renderer->scene_target.depth);
    render_temporal_texture(renderer, inputs->past, RENDER_UNIT_DETAIL, previous);
    if (vectors)
        render_temporal_texture(renderer, inputs->velocity, RENDER_UNIT_PACKED,
                                motion->target.color);
    glUniform1f(inputs->reuse, render_temporal_weight(state));
    const float *m = state->projection.m;
    glUniform4f(inputs->clip, m[TEMPORAL_XX], m[TEMPORAL_YY], m[TEMPORAL_ZZ], m[TEMPORAL_WZ]);
    glUniformMatrix4fv(inputs->transform, 1, GL_FALSE, state->reproject.m);
    render_post_draw_triangle(renderer, program, source);
    render_temporal_texture(renderer, inputs->depth, RENDER_UNIT_NORMAL, 0);
    render_temporal_texture(renderer, inputs->past, RENDER_UNIT_DETAIL, 0);
    if (vectors)
        render_temporal_texture(renderer, inputs->velocity, RENDER_UNIT_PACKED, 0);
    state->valid = true;
    unsigned phases = state->supersample ? SUPERSAMPLE_PHASES : TEMPORAL_PHASES;
    state->phase = (state->phase + 1) % phases;
    return output->color;
}

static render_status_t render_temporal_link(render_post_t *resolve,
                                             render_temporal_inputs_t *inputs,
                                             const char *fragment)
{
    assert(resolve && inputs && fragment);
    if (render_post_is_live(resolve))
        return RENDER_OK;
    render_status_t status = render_post_init(resolve, fragment);
    if (status != RENDER_OK)
        return status;
    shader_t shader = resolve->shader;
    inputs->depth = shader_uniform(shader, "u_depth");
    inputs->past = shader_uniform(shader, "u_past");
    inputs->transform = shader_uniform(shader, "u_transform");
    inputs->clip = shader_uniform(shader, "u_clip");
    inputs->reuse = shader_uniform(shader, "u_reuse");
    inputs->velocity = shader_uniform(shader, "u_velocity");
    return RENDER_OK;
}

static void render_temporal_texture(renderer_t *renderer, int32_t sampler, GLint unit,
                                     GLuint texture)
{
    assert(renderer && unit >= 0);
    glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    render_bind_texture(renderer, GL_TEXTURE_2D, texture);
    if (texture)
        glUniform1i(sampler, unit);
}

static float render_temporal_weight(render_temporal_t *state)
{
    assert(state && state->samples <= SUPERSAMPLE_PHASES);
    if (!state->used) {
        state->samples = state->supersample ? 1 : 0;
        return -1;
    }
    if (!state->supersample)
        return 0;
    assert(state->samples);
    if (state->samples < SUPERSAMPLE_PHASES)
        state->samples++;
    return 1.0f - 1.0f / (float)state->samples;
}
