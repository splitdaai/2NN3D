/* render_instances.c: stream consecutive visible spans through a private vertex array. */

#include <assert.h>
#include <math.h>

#include "gl.h"
#include "glsl.h"
#include "mesh_layout.h"
#include "render_instances.h"
#include "render_material.h"
#include "render_metrics.h"
#include "render_shadow.h"
#include "render_units.h"

enum {
    INSTANCE_ROOT = 6,
    INSTANCE_SCALE = 7,
    INSTANCE_COMPONENTS = 4
};

_Static_assert(offsetof(instance_t, yaw_rad) == sizeof(vec3_t), "packed yaw");
_Static_assert(offsetof(instance_t, scale) == INSTANCE_COMPONENTS * sizeof(float), "packed root");
_Static_assert(offsetof(instance_t, tint) == offsetof(instance_t, scale) + sizeof(float),
               "packed tint");

/* A draw pass shares its borrowed lighting data, clip matrix and eye across batches.
 * Setup and target sample detection are deferred until the first visible cell. */
typedef struct {
    const render_pass_t *pass;
    const render_day_view_t *day;
    scatter_view_t view;
    vec3_t wind;
    float bend_m;
    bool bound;
    bool multisampled;
    bool full_material;
    render_mesh_batch_t props;
} render_field_t;

/* Resolve all uniform locations once for a linked instance program. */
static void render_cache_instances(render_instances_t *state);

/* Checks finite coordinates before computing a conservative bound. */
static bool render_is_finite(vec3_t v);

/* Validates a nonempty batch and each instance span without scanning individual blades. */
static render_status_t render_check_batch(const render_batch_t *batch);

/* Configures an attribute that advances once per instance. */
static void render_divisor(GLuint slot, size_t offset);

/* Bind the receiver on the first visible cell and on transitions to or from grass. */
static void render_batch_view(renderer_t *renderer, render_field_t *field, bool full_material);

/* Select the visible part of a batch. Empty batches leave all GL state alone. */
static void render_batch(renderer_t *renderer, render_field_t *field,
                         const render_batch_t *batch);

/* Bind the borrowed batch's texture, mesh attributes and material for this view. */
static void render_batch_material(renderer_t *renderer, const render_batch_t *batch,
                                  const render_field_t *field);

/* Use a separate light selection for each visible cell with local emitters. */
static void render_lit_cells(renderer_t *renderer, render_field_t *field,
                             const render_batch_t *batch, size_t start);

/* Merge adjacent visible spans starting at a known visible cell. */
static void render_batch_cells(renderer_t *renderer, const scatter_view_t *view,
                               const render_batch_t *batch, size_t start);

/* Uploads only the consecutive visible range and counts the resulting triangles. */
static void render_run(renderer_t *renderer, const render_batch_t *batch, size_t first,
                       size_t count);

render_status_t render_instances_init(render_instances_t *state)
{
    if (state == NULL)
        return RENDER_ERR_ARG;
    shader_status_t built = shader_build(&state->shader, GLSL_INSTANCE_VERT, GLSL_INSTANCE_FRAG);
    if (built != SHADER_OK)
        return RENDER_ERR_SHADER;
    glGenVertexArrays(1, &state->vao);
    glGenBuffers(1, &state->vbo);
    if (state->vao == 0 || state->vbo == 0) {
        render_instances_deinit(state);
        return RENDER_ERR_GL;
    }
    glBindVertexArray(state->vao);
    glBindBuffer(GL_ARRAY_BUFFER, state->vbo);
    render_divisor(INSTANCE_ROOT, offsetof(instance_t, position));
    render_divisor(INSTANCE_SCALE, offsetof(instance_t, scale));
    glBindVertexArray(0);
    render_cache_instances(state);
    return RENDER_OK;
}

render_status_t render_props_init(render_instances_t *state)
{
    assert(state);
    if (state->props.shader.program)
        return RENDER_OK;
    shader_t *shader = &state->props.shader;
    if (shader_build(shader, GLSL_INSTANCE_VERT, GLSL_LOCAL_FRAG) != SHADER_OK)
        return RENDER_ERR_SHADER;
    render_cache_mesh(&state->props);
    state->prop_view_proj = shader_uniform(*shader, "u_view_proj");
    state->prop_distance = shader_uniform(*shader, "u_distance");
    state->prop_coverage = shader_uniform(*shader, "u_coverage");
    return RENDER_OK;
}

void render_instances_deinit(render_instances_t *state)
{
    if (state == NULL)
        return;
    shader_deinit(&state->props.shader);
    shader_deinit(&state->shader);
    glDeleteVertexArrays(1, &state->vao);
    glDeleteBuffers(1, &state->vbo);
    *state = (render_instances_t){0};
}

render_status_t render_instances_validate(const render_pass_t *pass)
{
    if (pass == NULL)
        return RENDER_ERR_ARG;
    if (pass->batch_count == 0)
        return RENDER_OK;
    if (pass->batch_count > SIZE_MAX / sizeof(render_batch_t))
        return RENDER_ERR_LIMIT;
    if (pass->batches == NULL || !render_is_finite(pass->env.wind_dir) ||
        !isfinite(pass->env.wind_time_s) || !isfinite(pass->env.wind_strength_m) ||
        pass->env.wind_strength_m < 0)
        return RENDER_ERR_ARG;
    for (size_t i = 0; i < pass->batch_count; i++) {
        const render_batch_t *batch = &pass->batches[i];
        if (batch->count == 0 && batch->cell_count == 0)
            continue;
        if (pass->appearance && pass->appearance->lighting.light_props && !batch->grass &&
            !scene_is_material_valid(&batch->material))
            return RENDER_ERR_ARG;
        render_status_t status = render_check_batch(batch);
        if (status != RENDER_OK)
            return status;
    }
    return RENDER_OK;
}

void render_instances_draw(renderer_t *renderer, const render_pass_t *pass, mat4_t view_proj,
                           const render_day_view_t *day)
{
    assert(renderer && pass && day);
    const render_env_t *env = &pass->env;
    vec3_t direction = vec_normalize(vec_make(env->wind_dir.x, 0, env->wind_dir.z));
    vec3_t wind = vec_scale(direction, env->wind_strength_m);
    render_field_t field = {
        .pass = pass, .day = day, .view = {.view_proj = view_proj, .eye = day->eye},
        .wind = wind, .bend_m = vec_length(wind),
        .props = {.pass = pass, .mesh = &renderer->instances.props, .uploaded = SIZE_MAX}
    };
    for (size_t i = 0; i < pass->batch_count; i++)
        render_batch(renderer, &field, &pass->batches[i]);
    if (!field.bound)
        return;
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glEnable(GL_CULL_FACE);
    glBindVertexArray(0);
}

static void render_cache_instances(render_instances_t *state)
{
    assert(state && state->shader.program);
    state->view_proj = shader_uniform(state->shader, "u_view_proj");
    state->wind = shader_uniform(state->shader, "u_wind");
    state->time = shader_uniform(state->shader, "u_time");
    state->distance = shader_uniform(state->shader, "u_distance");
    state->grass = shader_uniform(state->shader, "u_grass");
    state->albedo = shader_uniform(state->shader, "u_albedo");
    state->tint = shader_uniform(state->shader, "u_tint");
    state->cutoff = shader_uniform(state->shader, "u_cutoff");
    state->coverage = shader_uniform(state->shader, "u_coverage");
    state->fog_density = shader_uniform(state->shader, "u_fog_density");
    state->lighting = render_cache_lighting(state->shader);
    render_shadow_cache(&state->shadow, state->shader);
}

static bool render_is_finite(vec3_t v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static render_status_t render_check_batch(const render_batch_t *batch)
{
    assert(batch != NULL);
    if (batch->count > INT32_MAX || batch->count > (size_t)PTRDIFF_MAX / sizeof(instance_t))
        return RENDER_ERR_LIMIT;
    mesh_t mesh = batch->mesh;
    scene_material_t mat = batch->material;
    if (batch->instances == NULL || batch->cells == NULL || batch->cell_count == 0 ||
        batch->cell_count > batch->count || !mesh_is_live(mesh) || !mesh.vbo || !mesh.ebo ||
        mesh.index_count <= 0 || !isfinite(mesh.radius_m) || mesh.radius_m < 0 ||
        !batch->texture.id || !isfinite(batch->max_distance_m) || batch->max_distance_m < 0 ||
        (mat.blend != SCENE_OPAQUE && mat.blend != SCENE_CUTOUT) ||
        !(mat.cutoff >= 0 && mat.cutoff <= 1) || !render_is_finite(mat.tint) ||
        !isfinite(mat.fog_per_m) || mat.fog_per_m < 0)
        return RENDER_ERR_ARG;
    size_t end = 0;
    for (size_t i = 0; i < batch->cell_count; i++) {
        instance_cell_t cell = batch->cells[i];
        if (cell.first < end || cell.first >= batch->count || cell.count == 0 ||
            cell.count > batch->count - cell.first || !render_is_finite(cell.centre) ||
            !isfinite(cell.radius_m) || cell.radius_m < 0 ||
            !isfinite(cell.max_scale) || cell.max_scale <= 0)
            return RENDER_ERR_ARG;
        end = cell.first + cell.count;
    }
    return RENDER_OK;
}

static void render_divisor(GLuint slot, size_t offset)
{
    assert(offset < sizeof(instance_t));
    glEnableVertexAttribArray(slot);
    glVertexAttribPointer(slot, INSTANCE_COMPONENTS, GL_FLOAT, GL_FALSE,
                          (GLsizei)sizeof(instance_t), (const void *)offset);
    glVertexAttribDivisor(slot, 1);
}

static void render_batch_view(renderer_t *renderer, render_field_t *field, bool full_material)
{
    assert(renderer && field);
    const render_instances_t *state = &renderer->instances;
    if (!field->bound) {
        GLint samples = 0;
        glGetIntegerv(GL_SAMPLES, &samples);
        field->multisampled = samples > 1;
        field->bound = true;
        glBindVertexArray(state->vao);
    }
    field->full_material = full_material;
    const render_pass_t *pass = field->pass;
    const render_env_t *env = &pass->env;
    mat4_t clip = field->view.view_proj;
    if (full_material) {
        render_bind_surfaces(renderer, &field->props, field->day);
        glUniformMatrix4fv(state->prop_view_proj, 1, GL_FALSE, clip.m);
        if (env->shadow.strength > 0)
            glUniformMatrix4fv(state->props.shadow.clip, 1, GL_FALSE, renderer->shadow_clip.m);
        return;
    }
    render_bind_program(renderer, state->shader);
    vec3_t wind = field->wind;
    glUniform3f(state->wind, wind.x, 0, wind.z);
    glUniform1f(state->time, env->wind_time_s);
    glUniformMatrix4fv(state->view_proj, 1, GL_FALSE, clip.m);
    render_bind_lighting(&state->lighting, pass, field->day);
    render_shadow_bind(renderer, &state->shadow, env->shadow);
    if (env->shadow.strength > 0)
        glUniformMatrix4fv(state->shadow.clip, 1, GL_FALSE, renderer->shadow_clip.m);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    glUniform1i(state->albedo, RENDER_UNIT_ALBEDO);
}

static void render_batch(renderer_t *renderer, render_field_t *field, const render_batch_t *batch)
{
    assert(renderer && field && batch);
    scatter_view_t *view = &field->view;
    view->extent_m = batch->mesh.radius_m + (batch->grass ? field->bend_m : 0);
    view->max_distance_m = batch->max_distance_m;
    size_t start = 0;
    while (start < batch->cell_count && !scatter_is_visible(view, batch->cells[start]))
        start++;
    if (start == batch->cell_count)
        return;
    bool full = !batch->grass && field->pass->appearance->lighting.light_props;
    if (!field->bound || field->full_material != full)
        render_batch_view(renderer, field, full);
    render_batch_material(renderer, batch, field);
    if (full && field->pass->local_lights.count)
        render_lit_cells(renderer, field, batch, start);
    else
        render_batch_cells(renderer, view, batch, start);
}

static void render_batch_material(renderer_t *renderer, const render_batch_t *batch,
                                  const render_field_t *field)
{
    assert(renderer && batch && field);
    const render_instances_t *state = &renderer->instances;
    scene_material_t mat = batch->material;
    bool cutout = mat.blend == SCENE_CUTOUT;
    bool coverage = cutout && field->multisampled;
    if (coverage)
        glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    else
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    if (batch->grass)
        glDisable(GL_CULL_FACE);
    else
        glEnable(GL_CULL_FACE);
    if (field->full_material) {
        glUniform1i(state->prop_coverage, coverage);
        glUniform1f(state->prop_distance, batch->max_distance_m);
        render_apply_material(renderer, &field->props, &mat);
        glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    } else {
        glUniform1i(state->grass, batch->grass);
        glUniform1i(state->coverage, coverage);
        glUniform1f(state->distance, batch->max_distance_m);
        glUniform1f(state->cutoff, cutout ? mat.cutoff : 0);
        glUniform1f(state->fog_density, mat.fog_per_m);
        glUniform3f(state->tint, mat.tint.x, mat.tint.y, mat.tint.z);
    }
    render_bind_texture(renderer, GL_TEXTURE_2D, batch->texture.id);
    glBindBuffer(GL_ARRAY_BUFFER, batch->mesh.vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, batch->mesh.ebo);
    mesh_bind_attribs();
    glBindBuffer(GL_ARRAY_BUFFER, state->vbo);
}

static void render_lit_cells(renderer_t *renderer, render_field_t *field,
                             const render_batch_t *batch, size_t start)
{
    assert(renderer && field && batch && start < batch->cell_count);
    for (size_t i = start; i < batch->cell_count; i++) {
        instance_cell_t cell = batch->cells[i];
        if (i != start && !scatter_is_visible(&field->view, cell))
            continue;
        renderer->stats.cells_visible++;
        float radius = cell.radius_m + cell.max_scale * batch->mesh.radius_m;
        render_upload_lights(&field->props, mat_translate(cell.centre), radius);
        render_run(renderer, batch, cell.first, cell.count);
    }
}

static void render_batch_cells(renderer_t *renderer, const scatter_view_t *view,
                               const render_batch_t *batch, size_t start)
{
    assert(renderer && view && batch && start < batch->cell_count);
    /* The caller has already tested the first visible cell. */
    size_t first = batch->cells[start].first;
    size_t count = batch->cells[start].count;
    renderer->stats.cells_visible++;
    for (size_t i = start + 1; i < batch->cell_count; i++) {
        instance_cell_t cell = batch->cells[i];
        if (!scatter_is_visible(view, cell))
            continue;
        if (first + count != cell.first) {
            render_run(renderer, batch, first, count);
            count = 0;
            first = cell.first;
        }
        count += cell.count;
        renderer->stats.cells_visible++;
    }
    render_run(renderer, batch, first, count);
}

static void render_run(renderer_t *renderer, const render_batch_t *batch, size_t first,
                       size_t count)
{
    assert(renderer && batch && first <= batch->count && count <= batch->count - first);
    GLsizeiptr bytes = (GLsizeiptr)(count * sizeof(instance_t));
    glBufferData(GL_ARRAY_BUFFER, bytes, batch->instances + first, GL_STREAM_DRAW);
    renderer->stats.stream_bytes += (uint64_t)bytes;
    glDrawElementsInstanced(GL_TRIANGLES, batch->mesh.index_count, GL_UNSIGNED_INT, NULL,
                            (GLsizei)count);
    render_count_instances(renderer, batch->mesh, count);
}
