/* Continuous ballistic jets. Only emitter parameters cross the bus each frame. */
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl.h"
#include "render_metrics.h"
#include "render_particles.h"

enum {
    PARTICLE_CORNERS = 4,
    PARTICLE_TRIANGLES = 2,
    PARTICLE_LAST_ROW = MAT_ORDER - 1
};

/* A full steady-state stream with staggered births. A low-discrepancy sequence
 * assigns each particle a constant velocity within the local spread box. */
static const char PARTICLE_VERTEX[] =
    "uniform mat4 u_model_view, u_projection;\n"
    "uniform vec3 u_velocity, u_spread, u_acceleration;\n"
    "uniform vec4 u_clock;\n"
    "out vec2 v_corner;\n"
    "flat out float v_brightness;\n"
    "void main() {\n"
    "    float slot = float(gl_InstanceID) + 0.5;\n"
    "    float age = fract(u_clock.x - slot * u_clock.y);\n"
    "    float t = age * u_clock.z;\n"
    "    vec3 scatter = fract(slot * vec3(0.81917, 0.67104, 0.5497)) * 2.0 - 1.0;\n"
    "    vec3 velocity = u_velocity + scatter * u_spread;\n"
    "    vec3 center = t * (velocity + (0.5 * t) * u_acceleration);\n"
    "    vec4 eye = u_model_view * vec4(center, 1.0);\n"
    "    v_corner = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0 - 1.0;\n"
    "    eye.xy += v_corner * u_clock.w;\n"
    "    gl_Position = u_projection * eye;\n"
    "    v_brightness = smoothstep(0.0, 0.08, age) * (1.0 - age);\n"
    "}\n";

static const char PARTICLE_FRAGMENT[] =
    "uniform vec3 u_radiance;\n"
    "in vec2 v_corner;\n"
    "flat in float v_brightness;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "    float coverage = max(1.0 - dot(v_corner, v_corner), 0.0);\n"
    "    color = vec4(u_radiance * (coverage * coverage * v_brightness), 0.0);\n"
    "}\n";

/* Bind the live system's shader inputs once after successful linking. */
static void particle_gpu_locate(particle_gpu_t *system);

/* Check the borrowed jet's scalar ranges and affine transform. */
static bool particle_gpu_is_valid(const particle_jet_t *jet);

/* True for a vector whose three components are finite. */
static bool particle_gpu_is_finite(vec3_t value);

/* True for a finite nonnegative velocity spread or colour. */
static bool particle_gpu_is_positive(vec3_t value);

/* Add the borrowed system's light to the renderer's current depth-tested main view. */
static void particle_gpu_draw(const particle_gpu_t *system, renderer_t *renderer, mat4_t view,
                              mat4_t projection);

/* Issue one instanced strip draw with the live system's borrowed jet parameters. */
static void particle_gpu_submit(const particle_gpu_t *system, const particle_jet_t *jet,
                                mat4_t view);

particle_gpu_status_t particle_gpu_create(particle_gpu_t **out, size_t capacity)
{
    static const particle_ops_t ops = {.draw = particle_gpu_draw};
    if (!out || *out || !capacity)
        return PARTICLE_GPU_ERR_ARG;
    if (capacity > PARTICLE_GPU_LIMIT)
        return PARTICLE_GPU_ERR_LIMIT;
    particle_gpu_t *system = calloc(1, sizeof(*system) + capacity * sizeof(particle_jet_t));
    if (!system)
        return PARTICLE_GPU_ERR_ALLOC;
    if (shader_build(&system->shader, PARTICLE_VERTEX, PARTICLE_FRAGMENT) != SHADER_OK) {
        free(system);
        return PARTICLE_GPU_ERR_SHADER;
    }
    particle_gpu_locate(system);
    system->capacity = capacity;
    system->ops = &ops;
    *out = system;
    return PARTICLE_GPU_OK;
}

particle_gpu_status_t particle_gpu_set(particle_gpu_t *system, const particle_jet_t *jets,
                                       size_t count)
{
    if (!system || (count && !jets))
        return PARTICLE_GPU_ERR_ARG;
    if (count > system->capacity)
        return PARTICLE_GPU_ERR_LIMIT;
    size_t remaining = PARTICLE_GPU_LIMIT;
    for (size_t i = 0; i < count; ++i) {
        if (!particle_gpu_is_valid(&jets[i]))
            return PARTICLE_GPU_ERR_ARG;
        if (jets[i].count > remaining)
            return PARTICLE_GPU_ERR_LIMIT;
        remaining -= jets[i].count;
    }
    if (count)
        memcpy(system->jets, jets, count * sizeof(*jets));
    system->count = count;
    return PARTICLE_GPU_OK;
}

void particle_gpu_destroy(particle_gpu_t *system)
{
    if (!system)
        return;
    shader_deinit(&system->shader);
    free(system);
}

static void particle_gpu_locate(particle_gpu_t *system)
{
    assert(system && system->shader.program);
    shader_t shader = system->shader;
    system->model_view = shader_uniform(shader, "u_model_view");
    system->projection = shader_uniform(shader, "u_projection");
    system->velocity = shader_uniform(shader, "u_velocity");
    system->spread = shader_uniform(shader, "u_spread");
    system->acceleration = shader_uniform(shader, "u_acceleration");
    system->radiance = shader_uniform(shader, "u_radiance");
    system->clock = shader_uniform(shader, "u_clock");
}

static bool particle_gpu_is_valid(const particle_jet_t *jet)
{
    assert(jet);
    for (size_t i = 0; i < MAT_FLOATS; ++i) {
        if (!isfinite(jet->world.m[i]))
            return false;
        if (i % MAT_ORDER == PARTICLE_LAST_ROW && jet->world.m[i] != (i == MAT_FLOATS - 1))
            return false;
    }
    return jet->count && isfinite(jet->time_s) && jet->time_s >= 0 &&
           isfinite(jet->lifetime_s) && jet->lifetime_s > 0 &&
           isfinite(jet->radius_m) && jet->radius_m > 0 &&
           particle_gpu_is_finite(jet->velocity_mps) &&
           particle_gpu_is_finite(jet->acceleration_mps2) &&
           particle_gpu_is_positive(jet->spread_mps) &&
           particle_gpu_is_positive(jet->radiance);
}

static bool particle_gpu_is_finite(vec3_t value)
{
    return isfinite(value.x) && isfinite(value.y) && isfinite(value.z);
}

static bool particle_gpu_is_positive(vec3_t value)
{
    return particle_gpu_is_finite(value) && value.x >= 0 && value.y >= 0 && value.z >= 0;
}

static void particle_gpu_draw(const particle_gpu_t *system, renderer_t *renderer, mat4_t view,
                              mat4_t projection)
{
    assert(system && renderer && system->count <= system->capacity);
    if (!system->count)
        return;
    render_bind_program(renderer, system->shader);
    glUniformMatrix4fv(system->projection, 1, GL_FALSE, projection.m);
    glBindVertexArray(renderer->line_vao);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE);
    for (size_t i = 0; i < system->count; ++i) {
        const particle_jet_t *jet = &system->jets[i];
#ifdef NN3D_DRAW_TRACE
        render_trace_begin(renderer, RENDER_TRACE_PARTICLES, 0, NN_REF_NONE);
#endif
        particle_gpu_submit(system, jet, view);
#ifdef NN3D_DRAW_TRACE
        render_trace_end(renderer);
#endif
        renderer->stats.draw_calls++;
        renderer->stats.triangles += PARTICLE_TRIANGLES * jet->count;
        renderer->stats.instances_drawn += jet->count;
    }
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glBindVertexArray(0);
}

static void particle_gpu_submit(const particle_gpu_t *system, const particle_jet_t *jet,
                                mat4_t view)
{
    assert(system && jet && jet->count && jet->lifetime_s > 0);
    mat4_t model_view = mat_mul(view, jet->world);
    glUniformMatrix4fv(system->model_view, 1, GL_FALSE, model_view.m);
    vec3_t velocity = jet->velocity_mps;
    glUniform3f(system->velocity, velocity.x, velocity.y, velocity.z);
    vec3_t spread = jet->spread_mps;
    glUniform3f(system->spread, spread.x, spread.y, spread.z);
    vec3_t acceleration = jet->acceleration_mps2;
    glUniform3f(system->acceleration, acceleration.x, acceleration.y, acceleration.z);
    vec3_t colour = jet->radiance;
    glUniform3f(system->radiance, colour.x, colour.y, colour.z);
    double phase = fmod(jet->time_s, jet->lifetime_s) / jet->lifetime_s;
    glUniform4f(system->clock, (float)phase, 1 / (float)jet->count, jet->lifetime_s, jet->radius_m);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, PARTICLE_CORNERS, (GLsizei)jet->count);
}
