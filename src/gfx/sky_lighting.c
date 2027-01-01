/* Bake a static sky into a GGX radiance pyramid and a split-sum reflectance table. */

#include <assert.h>

#include "gl.h"
#include "glsl.h"
#include "nn3d/shader.h"
#include "nn3d/skybox.h"

enum {
    SKY_FACE_PX = 128,
    SKY_TABLE_PX = 64,
    SKY_TABLE_FACE = -1,
    SKY_TRIANGLE_VERTICES = 3,
    SKY_CHANNELS = 4
};

static const GLenum SKY_DISABLED[] = {
    GL_BLEND, GL_CULL_FACE, GL_SCISSOR_TEST, GL_DITHER, GL_RASTERIZER_DISCARD
};

enum { SKY_FLAGS = sizeof(SKY_DISABLED) / sizeof(SKY_DISABLED[0]) };

/* The source sampler and colour attachments must never refer to the same texture. */
static const char SKY_INTEGRATE[] =
    "uniform highp samplerCube u_source;\n"
    "uniform int u_face;\n"
    "uniform float u_roughness, u_side;\n"
    "out vec4 f_color;\n"
    "const int samples = 128;\n"
    "vec3 axis(vec2 p) {\n"
    "    if (u_face == 0) return vec3(1, -p.y, -p.x);\n"
    "    if (u_face == 1) return vec3(-1, -p.y, p.x);\n"
    "    if (u_face == 2) return vec3(p.x, 1, p.y);\n"
    "    if (u_face == 3) return vec3(p.x, -1, -p.y);\n"
    "    if (u_face == 4) return vec3(p.x, -p.y, 1);\n"
    "    return vec3(-p.x, -p.y, -1);\n"
    "}\n"
    /* Stratify the inverse GGX distribution in elevation, rotate by the golden angle. */
    "vec3 facet(int i, float a2) {\n"
    "    float u = (float(i) + 0.5) / float(samples);\n"
    "    float z = sqrt((1.0 - u) / ((1.0 - u) + u * a2));\n"
    "    float phi = float(i) * 2.39996323;\n"
    "    return vec3(sqrt(max(0.0, 1.0 - z*z)) * vec2(cos(phi), sin(phi)), z);\n"
    "}\n"
    /* V = N. The reflected direction has density D / 4. Match each fetch's
     * footprint to its solid angle. Roughness one gives cosine-weighted irradiance / pi. */
    "vec3 radiance(vec3 n, float a2) {\n"
    "    float width = float(textureSize(u_source, 0).x);\n"
    "    if (a2 == 0.0) return textureLod(u_source, n, max(0.0, log2(width / u_side))).rgb;\n"
    "    vec3 up = abs(n.z) < 0.99 ? vec3(0,0,1) : vec3(1,0,0);\n"
    "    vec3 x = normalize(cross(up, n));\n"
    "    mat3 frame = mat3(x, cross(n, x), n);\n"
    "    float area = 6.0 * width * width / (float(samples) * a2);\n"
    "    vec4 sum = vec4(0.0);\n"
    "    for (int i = 0; i < samples; ++i) {\n"
    "        vec3 h = facet(i, a2);\n"
    "        vec3 l = 2.0 * h.z * h - vec3(0,0,1);\n"
    "        if (l.z <= 0.0) break;\n"
    "        float d = (1.0 - h.z*h.z) + h.z*h.z*a2;\n"
    "        float lod = max(0.0, 0.5 * log2(area * d * d));\n"
    "        sum += vec4(textureLod(u_source, frame*l, lod).rgb, 1.0) * l.z;\n"
    "    }\n"
    "    return sum.rgb / sum.a;\n"
    "}\n"
    /* Integrate the same correlated Smith visibility as direct_light. The two
     * coefficients multiply F0 and unit grazing reflectance respectively. */
    "vec2 response(float nv, float a2) {\n"
    "    vec3 v = vec3(sqrt(1.0 - nv*nv), 0, nv);\n"
    "    vec2 sum = vec2(0.0);\n"
    "    for (int i = 0; i < samples; ++i) {\n"
    "        vec3 h = facet(i, a2);\n"
    "        float vh = clamp(dot(v, h), 0.0, 1.0);\n"
    "        float nl = 2.0 * vh * h.z - nv;\n"
    "        if (nl <= 0.0) continue;\n"
    "        float sv = nl * sqrt(nv*nv*(1.0-a2) + a2);\n"
    "        float sl = nv * sqrt(nl*nl*(1.0-a2) + a2);\n"
    "        float weight = 2.0 * nl * vh / (h.z * (sv + sl));\n"
    "        float f = pow(1.0 - vh, 5.0);\n"
    "        sum += vec2(1.0 - f, f) * weight;\n"
    "    }\n"
    "    return sum / float(samples);\n"
    "}\n"
    "void main() {\n"
    "    vec2 uv = gl_FragCoord.xy / u_side;\n"
    "    float r = u_face < 0 ? uv.y : u_roughness;\n"
    "    float a2 = r*r*r*r;\n"
    "    if (u_face < 0) f_color = vec4(response(uv.x, a2), 0, 1);\n"
    "    else f_color = vec4(radiance(normalize(axis(2.0*uv-1.0)), a2), 1);\n"
    "}\n";

/* Only unit zero is used. Restore its bindings as well as the active selector. */
typedef struct {
    GLint draw;
    GLint program;
    GLint array;
    GLint unit;
    GLint cube;
    GLint flat;
    GLint viewport[SKY_CHANNELS];
    GLboolean mask[SKY_CHANNELS];
    GLboolean enabled[SKY_FLAGS];
#ifndef __EMSCRIPTEN__
    GLboolean srgb;
#endif
} sky_state_t;

typedef struct {
    GLuint array;
    GLuint draw;
    GLint face;
    GLint roughness;
    GLint side;
} sky_filter_t;

/* Save the current drawing state into borrowed storage before filtering. */
static void sky_save_state(sky_state_t *out);

/* Restore all changed bindings and raster state from the borrowed snapshot. */
static void sky_restore_state(const sky_state_t *state);

/* Set up the temporary fullscreen target and shader for convolution. */
static void sky_begin_filter(sky_filter_t *out, shader_t shader);

/* Allocate a clamp-to-edge texture with levels through last for the filter to fill. */
static texture_t sky_make_texture(GLenum target, int32_t side, int32_t last);

/* Fill both maps owned by sky. Return SKYBOX_ERR_TEXTURE on allocation or draw failure. */
static skybox_status_t sky_fill_maps(skybox_t *sky, const sky_filter_t *filter);

/* Draw one attached colour image. Return SKYBOX_ERR_TEXTURE on attachment failure. */
static skybox_status_t sky_integrate(const sky_filter_t *filter, GLuint map, GLint level,
                                      GLint face);

skybox_status_t skybox_prepare_lighting(skybox_t *sky)
{
    if (!sky || !texture_is_live(sky->texture))
        return SKYBOX_ERR_ARG;
    if (texture_is_live(sky->radiance) && texture_is_live(sky->response))
        return SKYBOX_OK;
    shader_t shader = shader_empty();
    if (shader_build(&shader, GLSL_DAY_VERT, SKY_INTEGRATE) != SHADER_OK)
        return SKYBOX_ERR_SHADER;
    sky_state_t state = {0};
    sky_save_state(&state);
    sky_filter_t filter = {0};
    sky_begin_filter(&filter, shader);
    skybox_status_t status = sky_fill_maps(sky, &filter);
    sky_restore_state(&state);
    glDeleteFramebuffers(1, &filter.draw);
    glDeleteVertexArrays(1, &filter.array);
    shader_deinit(&shader);
    if (status != SKYBOX_OK) {
        texture_deinit(&sky->radiance);
        texture_deinit(&sky->response);
    }
    return status;
}

static void sky_save_state(sky_state_t *out)
{
    assert(out);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &out->draw);
    glGetIntegerv(GL_CURRENT_PROGRAM, &out->program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &out->array);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &out->unit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &out->cube);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &out->flat);
    glGetIntegerv(GL_VIEWPORT, out->viewport);
    glGetBooleanv(GL_COLOR_WRITEMASK, out->mask);
    for (size_t i = 0; i < SKY_FLAGS; ++i) {
        out->enabled[i] = glIsEnabled(SKY_DISABLED[i]);
        glDisable(SKY_DISABLED[i]);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
#ifndef __EMSCRIPTEN__
    out->srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    glEnable(GL_FRAMEBUFFER_SRGB);
#endif
}

static void sky_restore_state(const sky_state_t *state)
{
    assert(state);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)state->draw);
    glUseProgram((GLuint)state->program);
    glBindVertexArray((GLuint)state->array);
    glBindTexture(GL_TEXTURE_CUBE_MAP, (GLuint)state->cube);
    glBindTexture(GL_TEXTURE_2D, (GLuint)state->flat);
    glActiveTexture((GLenum)state->unit);
    const GLint *v = state->viewport;
    glViewport(v[0], v[1], v[2], v[3]);
    const GLboolean *mask = state->mask;
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    for (size_t i = 0; i < SKY_FLAGS; ++i) {
        if (state->enabled[i])
            glEnable(SKY_DISABLED[i]);
    }
#ifndef __EMSCRIPTEN__
    if (!state->srgb)
        glDisable(GL_FRAMEBUFFER_SRGB);
#endif
}

static void sky_begin_filter(sky_filter_t *out, shader_t shader)
{
    assert(out && shader.program);
    glGenFramebuffers(1, &out->draw);
    glGenVertexArrays(1, &out->array);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out->draw);
    glBindVertexArray(out->array);
    shader_use(shader);
    glUniform1i(shader_uniform(shader, "u_source"), 0);
    out->face = shader_uniform(shader, "u_face");
    out->side = shader_uniform(shader, "u_side");
    out->roughness = shader_uniform(shader, "u_roughness");
}

static texture_t sky_make_texture(GLenum target, int32_t side, int32_t last)
{
    assert(side > 0 && last >= 0);
    GLuint name = 0;
    glGenTextures(1, &name);
    if (!name)
        return texture_empty();
    glBindTexture(target, name);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, last ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, last);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (target == GL_TEXTURE_CUBE_MAP)
        glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    return (texture_t){.id = name, .width_px = side, .height_px = side};
}

static skybox_status_t sky_fill_maps(skybox_t *sky, const sky_filter_t *filter)
{
    assert(sky && filter);
    if (!filter->draw || !filter->array)
        return SKYBOX_ERR_TEXTURE;
    sky->radiance = sky_make_texture(GL_TEXTURE_CUBE_MAP, SKY_FACE_PX, SKYBOX_DIFFUSE_LEVEL);
    sky->response = sky_make_texture(GL_TEXTURE_2D, SKY_TABLE_PX, 0);
    if (!sky->radiance.id || !sky->response.id)
        return SKYBOX_ERR_TEXTURE;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SKY_TABLE_PX, SKY_TABLE_PX, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    for (GLint level = 0; level <= SKYBOX_DIFFUSE_LEVEL; ++level) {
        GLsizei side = SKY_FACE_PX >> level;
        for (GLenum face = 0; face < TEXTURE_CUBE_FACES; ++face) {
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, level, GL_SRGB8_ALPHA8,
                         side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        }
    }
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky->texture.id);
    skybox_status_t status = sky_integrate(filter, sky->response.id, 0, SKY_TABLE_FACE);
    if (status != SKYBOX_OK)
        return status;
    for (GLint level = 0; level <= SKYBOX_DIFFUSE_LEVEL; ++level) {
        for (GLint face = 0; face < TEXTURE_CUBE_FACES; ++face) {
            status = sky_integrate(filter, sky->radiance.id, level, face);
            if (status != SKYBOX_OK)
                return status;
        }
    }
    return glGetError() == GL_NO_ERROR ? SKYBOX_OK : SKYBOX_ERR_TEXTURE;
}

static skybox_status_t sky_integrate(const sky_filter_t *filter, GLuint map, GLint level,
                                      GLint face)
{
    assert(filter && map && level >= 0);
    GLenum target = face == SKY_TABLE_FACE ? GL_TEXTURE_2D :
                    GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face;
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, map, level);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return SKYBOX_ERR_TEXTURE;
    GLsizei side = face == SKY_TABLE_FACE ? SKY_TABLE_PX : SKY_FACE_PX >> level;
    glViewport(0, 0, side, side);
    glUniform1f(filter->side, (float)side);
    glUniform1i(filter->face, face);
    glUniform1f(filter->roughness, (float)level / (float)SKYBOX_DIFFUSE_LEVEL);
    glDrawArrays(GL_TRIANGLES, 0, SKY_TRIANGLE_VERTICES);
    return SKYBOX_OK;
}
