/* render_instances.c: draw visible spans from streamed or resident instance buffers. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "gl.h"
#include "glsl.h"
#include "mesh_layout.h"
#include "nn3d/mesh_gpu.h"
#include "render_instances.h"
#include "render_material.h"
#include "render_metrics.h"
#include "render_shadow.h"
#include "render_units.h"

enum { INSTANCE_UPLOAD_LIMIT_BYTES = 2 * 1024 * 1024 };

_Static_assert(offsetof(instance_t, yaw_rad) == sizeof(vec3_t), "packed yaw");
_Static_assert(offsetof(instance_t, scale) == INSTANCE_COMPONENTS * sizeof(float), "packed root");
_Static_assert(offsetof(instance_t, tint) == offsetof(instance_t, scale) + sizeof(float),
               "packed tint");

/* A draw pass shares its borrowed lighting data, clip matrix and eye across batches.
 * Setup and target sample detection are deferred until the first visible cell. */
typedef struct {
    const render_pass_t *pass;
    const render_day_view_t *day;
    const render_instance_program_t *program;
    const render_batch_t *previous;
    scatter_view_t view;
    vec3_t wind;
    float bend_m;
    GLuint vao;
    bool bound;
    bool samples_known;
    bool multisampled;
    bool full_material;
    render_mesh_batch_t props;
} render_field_t;

/* Attach the borrowed mesh to the current private array, leaving the instance buffer bound. */
static void render_attach_mesh(mesh_t mesh, GLuint buffer);

/* Set up the packed attributes on the current private array. */
static void render_attach_instances(void);

/* Resolve all uniform locations once for a linked instance program. */
static void render_cache_instances(render_instance_program_t *state);

#ifdef __EMSCRIPTEN__
/* Try each optional program once. Failure keeps the next, less specialised path available. */
static bool render_try_program(render_instance_program_t *program, bool *tried,
                               const char *vert, const char *frag);
#endif

/* Choose the general shader unless the entire pass can skip discard and shadow lookups. */
static const render_instance_program_t *render_choose_instances(render_instances_t *state,
                                                                const render_pass_t *pass);

/* Compare only the inputs used by the simple receiver, within one pass and program. */
static bool render_same_surface(const render_batch_t *a, const render_batch_t *b);

/* Checks finite coordinates before computing a conservative bound. */
static bool render_is_finite(vec3_t v);

/* True for one CPU source or one live snapshot of the same mesh with matching count. */
static bool render_has_source(const render_batch_t *batch);

/* Validates a nonempty batch and each instance span without scanning individual blades. */
static render_status_t render_check_batch(const render_batch_t *batch);

/* Emulate base instance on GL 3.3 and WebGL 2 by shifting attributes together. */
static void render_set_base(size_t first);

/* Bind the receiver on the first visible cell and on transitions to or from grass. */
static void render_batch_view(renderer_t *renderer, render_field_t *field, bool full_material);

/* Select the visible part of a batch. Empty batches leave all GL state alone. */
static void render_batch(renderer_t *renderer, render_field_t *field,
                         const render_batch_t *batch);

/* Bind the private array for this batch, rebuilding only streamed mesh bindings. */
static void render_bind_batch(render_field_t *field, const render_instances_t *state,
                              const render_batch_t *batch);

/* White receivers only need fresh uniforms when lighting, tint or fading changes. */
static void render_plain_material(render_instances_t *state, const render_batch_t *batch,
                                  const render_field_t *field);

/* Bind the borrowed batch's texture and material for this view. */
static void render_batch_material(renderer_t *renderer, const render_batch_t *batch,
                                  const render_field_t *field);

/* Use a separate light selection for each visible cell with local emitters. */
static void render_lit_cells(renderer_t *renderer, render_field_t *field,
                             const render_batch_t *batch, size_t start);

/* Merge adjacent visible spans starting at a known visible cell. */
static void render_batch_cells(renderer_t *renderer, const scatter_view_t *view,
                               const render_batch_t *batch, size_t start);

/* Select or upload a single consecutive visible range. Count the resulting triangles. */
static void render_run(renderer_t *renderer, const render_batch_t *batch, size_t first,
                       size_t count);

/* Upload one borrowed visible span. Return its slot for fencing or NULL for ordinary draws. */
static render_upload_slot_t *render_stream_span(renderer_t *renderer, const render_batch_t *batch,
                                                 size_t first, size_t count);

/* Find a safe upload destination. Return NULL on exhaustion or a failed sync. */
static render_upload_slot_t *render_next_upload(render_upload_pool_t *pool);

/* Poll an existing fence once. Only a completed draw permits the buffer to be reused. */
static bool render_upload_ready(render_upload_pool_t *pool, render_upload_slot_t *slot);

/* Redirect both packed attributes together. A NULL slot restores the ordinary buffer. */
static void render_select_upload(render_instances_t *state, const render_upload_slot_t *slot);

/* Protect the optional slot until its draw completes. On failure retire the whole pool. */
static void render_fence_upload(render_upload_pool_t *pool, render_upload_slot_t *slot);

render_status_t render_resident_init(render_resident_t *resident, const render_batch_t *batch)
{
    if (!resident || resident->vao || resident->vbo || resident->part_tints ||
        !batch || batch->resident || batch->tints || !batch->count)
        return RENDER_ERR_ARG;
    render_status_t status = render_check_batch(batch);
    if (status != RENDER_OK)
        return status;
    return render_resident_upload(resident, batch->mesh, batch->instances, batch->count);
}

bool render_positions_valid(const mesh_cpu_t *source)
{
    assert(source && source->vertices);
    for (size_t i = 0; i < source->vertex_count; i++) {
        const mesh_vertex_t *v = &source->vertices[i];
        float squared = v->px * v->px + v->py * v->py + v->pz * v->pz;
        if (!isfinite(squared))
            return false;
    }
    return true;
}

bool render_is_part_pose(instance_t pose)
{
    return pose.scale == 1 && pose.tint.x == 1 && pose.tint.y == 1 && pose.tint.z == 1 &&
           render_is_finite(pose.position) && isfinite(pose.yaw_rad);
}

render_status_t render_resident_upload(render_resident_t *resident, mesh_t mesh,
                                        const instance_t *items, size_t count)
{
    glGenVertexArrays(1, &resident->vao);
    glGenBuffers(1, &resident->vbo);
    if (!resident->vao || !resident->vbo) {
        render_resident_deinit(resident);
        return RENDER_ERR_GL;
    }
    glBindVertexArray(resident->vao);
    render_attach_mesh(mesh, resident->vbo);
    GLsizeiptr bytes = (GLsizeiptr)(count * sizeof(instance_t));
    glBufferData(GL_ARRAY_BUFFER, bytes, items, GL_STATIC_DRAW);
    render_attach_instances();
    glBindVertexArray(0);
    if (!render_device_is_ok()) {
        render_resident_deinit(resident);
        return RENDER_ERR_GL;
    }
    resident->count = count;
    resident->mesh = mesh;
    resident->first = 0;
    return RENDER_OK;
}

render_status_t render_resident_update(render_resident_t *resident, size_t first,
                                        const instance_t *items, size_t count)
{
    if (!resident || !resident->vao || !resident->vbo || !items || !count ||
        first >= resident->count || count > resident->count - first)
        return RENDER_ERR_ARG;
    if (resident->part_tints && !render_is_part_pose(*items))
        return RENDER_ERR_ARG;
    assert(resident->count <= (size_t)PTRDIFF_MAX / sizeof(*items));
    GLintptr offset = (GLintptr)(first * sizeof(*items));
    GLsizeiptr bytes = (GLsizeiptr)(count * sizeof(*items));
    glBindBuffer(GL_ARRAY_BUFFER, resident->vbo);
    /* A complete replacement can retire storage still being read by an earlier frame.
     * Subranges must preserve the records on both sides of the edit. */
    if (count == resident->count)
        glBufferData(GL_ARRAY_BUFFER, bytes, items, GL_STREAM_DRAW);
    else
        glBufferSubData(GL_ARRAY_BUFFER, offset, bytes, items);
    return RENDER_OK;
}

void render_resident_deinit(render_resident_t *resident)
{
    if (!resident)
        return;
    if (resident->part_tints)
        glDeleteBuffers(1, &resident->part_tints);
    if (resident->face_ebo)
        glDeleteBuffers(1, &resident->face_ebo);
    if (resident->owns_mesh)
        mesh_deinit(&resident->mesh);
    if (resident->vao)
        glDeleteVertexArrays(1, &resident->vao);
    if (resident->vbo)
        glDeleteBuffers(1, &resident->vbo);
    *resident = (render_resident_t){0};
}

render_status_t render_instances_init(render_instances_t *state)
{
    if (state == NULL)
        return RENDER_ERR_ARG;
    shader_t *shader = &state->general.shader;
    shader_status_t built = shader_build(shader, GLSL_INSTANCE_VERT, GLSL_INSTANCE_FRAG);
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
    render_attach_instances();
    glBindVertexArray(0);
    render_cache_instances(&state->general);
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
    shader_deinit(&state->faces.shader);
    shader_deinit(&state->plain.shader);
    shader_deinit(&state->solid.shader);
    shader_deinit(&state->general.shader);
    for (size_t i = 0; i < RENDER_UPLOAD_SLOTS; ++i) {
        render_upload_slot_t *slot = &state->uploads.slots[i];
        if (slot->fence)
            glDeleteSync(slot->fence);
        if (slot->vbo)
            glDeleteBuffers(1, &slot->vbo);
    }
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
        .program = render_choose_instances(&renderer->instances, pass),
        .wind = wind, .bend_m = vec_length(wind),
        .props = {.pass = pass, .mesh = &renderer->instances.props, .uploaded = SIZE_MAX}
    };
    renderer->instances.uploads.cursor = 0;
    for (size_t i = 0; i < pass->batch_count; i++)
        render_batch(renderer, &field, &pass->batches[i]);
    if (!field.bound)
        return;
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glEnable(GL_CULL_FACE);
    glBindVertexArray(0);
}

static void render_attach_mesh(mesh_t mesh, GLuint buffer)
{
    assert(mesh.vbo && mesh.ebo && buffer);
    glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.ebo);
    mesh_bind_attribs(mesh.split_vertices);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
}

static void render_attach_instances(void)
{
    glEnableVertexAttribArray(INSTANCE_ROOT);
    glEnableVertexAttribArray(INSTANCE_SCALE);
    glEnableVertexAttribArray(INSTANCE_TINT);
    glVertexAttribDivisor(INSTANCE_ROOT, 1);
    glVertexAttribDivisor(INSTANCE_SCALE, 1);
    glVertexAttribDivisor(INSTANCE_TINT, 1);
    render_set_base(0);
}

static void render_cache_instances(render_instance_program_t *state)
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

#ifdef __EMSCRIPTEN__
static bool render_try_program(render_instance_program_t *program, bool *tried,
                               const char *vert, const char *frag)
{
    if (!*tried) {
        *tried = true;
        if (shader_build(&program->shader, vert, frag) == SHADER_OK)
            render_cache_instances(program);
    }
    return program->shader.program != 0;
}
#endif

static const render_instance_program_t *render_choose_instances(render_instances_t *state,
                                                                const render_pass_t *pass)
{
    assert(state && pass && pass->appearance);
    /* Keep desktop rasterization stable. On macOS GL, switching to early depth
     * rejection changes interpolation rounding in the fogged cutout fixture. */
#ifndef __EMSCRIPTEN__
    (void)pass;
    return &state->general;
#else
    if (!pass->batch_count || pass->daylight || pass->planar || pass->env.shadow.strength > 0 ||
        pass->appearance->lighting.light_props)
        return &state->general;
    bool plain = true, faceted = true, shared = false;
    for (size_t i = 0; i < pass->batch_count; ++i) {
        const render_batch_t *batch = pass->batches + i;
        if (!batch->count)
            continue;
        if (batch->grass || batch->material.blend != SCENE_OPAQUE)
            return &state->general;
        plain &= batch->texture.solid_white;
        faceted &= batch->resident && batch->resident->faceted;
        shared |= batch->resident && batch->resident->face_ebo;
    }
    if (plain && faceted && shared &&
        render_try_program(&state->faces, &state->tried_faces,
                           GLSL_INSTANCE_FACE_VERT, GLSL_INSTANCE_FACE_FRAG))
        return &state->faces;
    if (plain && render_try_program(&state->plain, &state->tried_plain,
                                    GLSL_INSTANCE_VERT, GLSL_INSTANCE_PLAIN_FRAG))
        return &state->plain;
    if (render_try_program(&state->solid, &state->tried_solid,
                           GLSL_INSTANCE_VERT, GLSL_INSTANCE_SOLID_FRAG))
        return &state->solid;
    return &state->general;
#endif
}

static bool render_same_surface(const render_batch_t *a, const render_batch_t *b)
{
    assert(b);
    if (!a || a->grass != b->grass || a->texture.id != b->texture.id ||
        a->max_distance_m != b->max_distance_m)
        return false;
    const scene_material_t *x = &a->material;
    const scene_material_t *y = &b->material;
    return x->blend == y->blend && x->cutoff == y->cutoff && x->fog_per_m == y->fog_per_m &&
           x->tint.x == y->tint.x && x->tint.y == y->tint.y && x->tint.z == y->tint.z;
}

static bool render_is_finite(vec3_t v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool render_has_source(const render_batch_t *batch)
{
    assert(batch);
    const render_resident_t *resident = batch->resident;
    const render_tints_t *tints = batch->tints;
    if (tints && (batch->instances || !tints->vao || !tints->poses || !tints->colors ||
                  tints->count != batch->count || (resident && resident->part_tints)))
        return false;
    if (!resident)
        return batch->instances != NULL || tints != NULL;
    mesh_t mesh = batch->mesh;
    mesh_t source = resident->mesh;
    return !batch->instances && resident->vao && resident->vbo && resident->count == batch->count &&
           mesh.vao == source.vao && mesh.vbo == source.vbo && mesh.ebo == source.ebo &&
           mesh.index_count == source.index_count && mesh.radius_m == source.radius_m &&
           mesh.sequential == source.sequential && mesh.split_vertices == source.split_vertices;
}

static render_status_t render_check_batch(const render_batch_t *batch)
{
    assert(batch != NULL);
    if (batch->count > INT32_MAX || batch->count > (size_t)PTRDIFF_MAX / sizeof(instance_t))
        return RENDER_ERR_LIMIT;
    mesh_t mesh = batch->mesh;
    scene_material_t mat = batch->material;
    if (mesh.part_tints || !render_has_source(batch) || !batch->cells || !batch->cell_count ||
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

static void render_set_base(size_t first)
{
    assert(first < (size_t)PTRDIFF_MAX / sizeof(instance_t));
    size_t base = first * sizeof(instance_t);
    GLsizei stride = (GLsizei)sizeof(instance_t);
    glVertexAttribPointer(INSTANCE_ROOT, INSTANCE_COMPONENTS, GL_FLOAT, GL_FALSE, stride,
                          (const void *)(base + offsetof(instance_t, position)));
    glVertexAttribPointer(INSTANCE_SCALE, 1, GL_FLOAT, GL_FALSE, stride,
                          (const void *)(base + offsetof(instance_t, scale)));
    glVertexAttribPointer(INSTANCE_TINT, INSTANCE_RGB, GL_FLOAT, GL_FALSE, stride,
                          (const void *)(base + offsetof(instance_t, tint)));
}

static void render_batch_view(renderer_t *renderer, render_field_t *field, bool full_material)
{
    assert(renderer && field);
    const render_instances_t *state = &renderer->instances;
    field->bound = true;
    field->previous = NULL;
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
    const render_instance_program_t *program = field->program;
    render_bind_program(renderer, program->shader);
    glUniformMatrix4fv(program->view_proj, 1, GL_FALSE, clip.m);
    if (program == &state->plain || program == &state->faces)
        return;
    render_bind_lighting(&program->lighting, pass, field->day);
    if (program == &state->general) {
        vec3_t wind = field->wind;
        glUniform3f(program->wind, wind.x, 0, wind.z);
        glUniform1f(program->time, env->wind_time_s);
        render_shadow_bind(renderer, &program->shadow, env->shadow);
        if (env->shadow.strength > 0)
            glUniformMatrix4fv(program->shadow.clip, 1, GL_FALSE, renderer->shadow_clip.m);
    }
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    glUniform1i(program->albedo, RENDER_UNIT_ALBEDO);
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
    /* Only alpha-to-coverage needs a sample count. An opaque view can skip the
     * synchronous driver query, even if an invisible cutout shares the pass. */
    if (batch->material.blend == SCENE_CUTOUT && !field->samples_known) {
        GLint samples = 0;
        glGetIntegerv(GL_SAMPLES, &samples);
        field->multisampled = samples > 1;
        field->samples_known = true;
    }
    render_bind_batch(field, &renderer->instances, batch);
    if (full || !render_same_surface(field->previous, batch))
        render_batch_material(renderer, batch, field);
    field->previous = batch;
    if (full && field->pass->local_lights.count)
        render_lit_cells(renderer, field, batch, start);
    else
        render_batch_cells(renderer, view, batch, start);
}

static void render_bind_batch(render_field_t *field, const render_instances_t *state,
                              const render_batch_t *batch)
{
    assert(field && state && batch);
    render_resident_t *resident = batch->resident;
    render_tints_t *tints = batch->tints;
    GLuint vao = tints ? tints->vao : resident ? resident->vao : state->vao;
    if (field->vao != vao) {
        glBindVertexArray(vao);
        field->vao = vao;
    }
    bool faces = field->program == &state->faces;
    if (tints) {
        /* Alternate indices belong to the mesh. Each VAO tracks its own element buffer. */
        mesh_t mesh = batch->mesh;
        tints->using_faces = faces && resident && resident->face_ebo;
        if (tints->using_faces)
            mesh.ebo = resident->face_ebo;
        render_attach_mesh(mesh, state->vbo);
        return;
    }
    if (!resident) {
        render_attach_mesh(batch->mesh, state->vbo);
        return;
    }
    if (resident->face_ebo && faces != resident->using_faces)
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, faces ? resident->face_ebo : batch->mesh.ebo);
    resident->using_faces = faces;
}

static void render_plain_material(render_instances_t *state, const render_batch_t *batch,
                                  const render_field_t *field)
{
    assert(state && batch && field);
    const render_instance_program_t *program = field->program;
    assert(program == &state->plain || program == &state->faces);
    const render_env_t *env = &field->pass->env;
    render_plain_inputs_t inputs = {
        .light_dir = env->light_dir, .sun = vec_scale(env->sun_color, env->sun_intensity),
        .ambient = env->ambient, .fog = env->fog_color, .tint = batch->material.tint,
        .fog_per_m = batch->material.fog_per_m, .distance_m = batch->max_distance_m
    };
    /* The vertex shader reads the eye only for distance fading. */
    if (inputs.distance_m > 0)
        inputs.eye = field->day->eye;
    if (state->cached_program == program->shader.program &&
        !memcmp(&inputs, &state->plain_inputs, sizeof(inputs)))
        return;
    render_bind_lighting(&program->lighting, field->pass, field->day);
    glUniform1f(program->distance, inputs.distance_m);
    glUniform1f(program->fog_density, inputs.fog_per_m);
    glUniform3f(program->tint, inputs.tint.x, inputs.tint.y, inputs.tint.z);
    state->plain_inputs = inputs;
    state->cached_program = program->shader.program;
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
    if (field->program == &state->plain || field->program == &state->faces) {
        render_plain_material(&renderer->instances, batch, field);
        return;
    }
    if (field->full_material) {
        glUniform1i(state->prop_coverage, coverage);
        glUniform1f(state->prop_distance, batch->max_distance_m);
        render_apply_material(renderer, &field->props, &mat);
        glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    } else {
        const render_instance_program_t *program = field->program;
        if (program == &state->general) {
            glUniform1i(program->grass, batch->grass);
            glUniform1i(program->coverage, coverage);
            glUniform1f(program->cutoff, cutout ? mat.cutoff : 0);
        }
        glUniform1f(program->distance, batch->max_distance_m);
        glUniform1f(program->fog_density, mat.fog_per_m);
        glUniform3f(program->tint, mat.tint.x, mat.tint.y, mat.tint.z);
    }
    render_bind_texture(renderer, GL_TEXTURE_2D, batch->texture.id);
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
        render_upload_lights(renderer, &field->props, mat_translate(cell.centre), radius);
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
    render_resident_t *resident = batch->resident;
    render_upload_slot_t *slot = NULL;
#ifdef NN3D_DRAW_TRACE
    render_trace_begin(renderer, RENDER_TRACE_INSTANCES, batch->mesh.vao, NN_REF_NONE);
#endif
    if (batch->tints) {
        if (batch->tints->first != first)
            render_tints_base(batch->tints, first);
    } else if (!resident) {
        slot = render_stream_span(renderer, batch, first, count);
    } else if (resident->first != first) {
        glBindBuffer(GL_ARRAY_BUFFER, resident->vbo);
        render_set_base(first);
        resident->first = first;
    }
    bool faces = batch->tints ? batch->tints->using_faces : resident && resident->using_faces;
    if (batch->mesh.sequential && !faces)
        glDrawArraysInstanced(GL_TRIANGLES, 0, batch->mesh.index_count, (GLsizei)count);
    else
        glDrawElementsInstanced(GL_TRIANGLES, batch->mesh.index_count, GL_UNSIGNED_INT, NULL,
                                (GLsizei)count);
#ifdef NN3D_DRAW_TRACE
    render_trace_end(renderer);
#endif
    if (slot)
        render_fence_upload(&renderer->instances.uploads, slot);
    render_count_instances(renderer, batch->mesh, count);
}

static render_upload_slot_t *render_stream_span(renderer_t *renderer, const render_batch_t *batch,
                                                 size_t first, size_t count)
{
    assert(renderer && batch && batch->instances);
    assert(count && count <= (size_t)PTRDIFF_MAX / sizeof(instance_t));
    render_instances_t *state = &renderer->instances;
    const instance_t *items = batch->instances + first;
    size_t bytes = count * sizeof(instance_t);
    render_upload_slot_t *slot = NULL;
    if (batch->rotate_uploads && bytes <= INSTANCE_UPLOAD_LIMIT_BYTES)
        slot = render_next_upload(&state->uploads);
    if (slot || state->uploads.alternate_bound)
        render_select_upload(state, slot);
    if (slot && bytes <= slot->capacity_bytes) {
        glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)bytes, items);
    } else {
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, items, GL_STREAM_DRAW);
        if (slot)
            slot->capacity_bytes = bytes;
    }
    renderer->stats.stream_bytes += bytes;
    if (slot)
        renderer->stats.stream_rotations++;
    else if (batch->rotate_uploads)
        renderer->stats.stream_fallbacks++;
    return slot;
}

static render_upload_slot_t *render_next_upload(render_upload_pool_t *pool)
{
    assert(pool && pool->cursor <= RENDER_UPLOAD_SLOTS);
    while (!pool->disabled && pool->cursor < RENDER_UPLOAD_SLOTS) {
        render_upload_slot_t *slot = &pool->slots[pool->cursor++];
        if (!slot->vbo) {
            glGenBuffers(1, &slot->vbo);
            return slot->vbo ? slot : NULL;
        }
        if (render_upload_ready(pool, slot))
            return slot;
    }
    return NULL;
}

static bool render_upload_ready(render_upload_pool_t *pool, render_upload_slot_t *slot)
{
    assert(pool && !pool->disabled);
    assert(slot && slot->fence);
    /* A browser may not report completion until control returns to its event loop. */
    GLenum result = glClientWaitSync(slot->fence, 0, 0);
    if (result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED) {
        pool->disabled = result != GL_TIMEOUT_EXPIRED;
        return false;
    }
    glDeleteSync(slot->fence);
    slot->fence = NULL;
    return true;
}

static void render_select_upload(render_instances_t *state, const render_upload_slot_t *slot)
{
    assert(state && state->vbo);
    assert(!slot || slot->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, slot ? slot->vbo : state->vbo);
    render_set_base(0);
    state->uploads.alternate_bound = slot != NULL;
}

static void render_fence_upload(render_upload_pool_t *pool, render_upload_slot_t *slot)
{
    assert(pool && !pool->disabled);
    assert(slot && slot->vbo && !slot->fence);
    slot->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!slot->fence)
        pool->disabled = true;
}
