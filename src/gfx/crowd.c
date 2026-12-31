/* One pose texture and one instanced draw per animated mesh. */
#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "gl.h"
#include "glsl.h"
#include "mesh_layout.h"
#include "nn3d/crowd.h"
#include "render_crowd.h"
#include "render_metrics.h"
#include "render_shadow.h"
#include "render_units.h"

enum {
    CROWD_ROOT = 6,
    CROWD_SCALE = 7,
    CROWD_PHASE = 8,
    CROWD_COMPONENTS = 4,
    CROWD_ATLAS_UNIT = 2
};

_Static_assert(sizeof(mat4_t) == MAT_FLOATS * sizeof(float), "packed palette");
_Static_assert(offsetof(instance_t, yaw_rad) == sizeof(vec3_t), "packed yaw");
_Static_assert(offsetof(instance_t, scale) == CROWD_COMPONENTS * sizeof(float), "packed root");
_Static_assert(offsetof(instance_t, tint) == offsetof(instance_t, scale) + sizeof(float),
               "packed tint");

/* Each joint occupies four successive columns. Nearest fetches avoid requiring
 * float texture filtering. Interpolation is explicit across the last-frame seam. */
static const char CROWD_VERTEX[] =
    "in vec3 a_position;\n"
    "in vec3 a_normal;\n"
    "in vec2 a_uv;\n"
    "layout(location=4) in vec4 a_joints;\n"
    "layout(location=5) in vec4 a_weights;\n"
    "layout(location=6) in vec4 a_root_yaw;\n"
    "layout(location=7) in vec4 a_scale_tint;\n"
    "layout(location=8) in float a_phase;\n"
    "uniform highp sampler2D u_poses;\n"
    "uniform float u_frame;\n"
    "uniform mat4 u_view_proj;\n"
    "uniform mat4 u_shadow_clip;\n"
    "out vec3 v_normal;\n"
    "out vec3 v_world;\n"
    "out vec2 v_uv;\n"
    "out vec3 v_shadow;\n"
    "flat out vec3 v_tint;\n"
    "mat4 joint(int index, int frame) {\n"
    "    int x = index * 4;\n"
    "    return mat4(texelFetch(u_poses, ivec2(x, frame), 0),\n"
    "                texelFetch(u_poses, ivec2(x+1, frame), 0),\n"
    "                texelFetch(u_poses, ivec2(x+2, frame), 0),\n"
    "                texelFetch(u_poses, ivec2(x+3, frame), 0));\n"
    "}\n"
    "mat4 skin_at(int frame) {\n"
    "    ivec4 j = ivec4(a_joints);\n"
    "    mat4 m = joint(j.x, frame) * a_weights.x;\n"
    "    if (a_weights.y > 0.0) m += joint(j.y, frame) * a_weights.y;\n"
    "    if (a_weights.z > 0.0) m += joint(j.z, frame) * a_weights.z;\n"
    "    if (a_weights.w > 0.0) m += joint(j.w, frame) * a_weights.w;\n"
    "    return m;\n"
    "}\n"
    "void main() {\n"
    "    int count = textureSize(u_poses, 0).y;\n"
    "    float f = u_frame + a_phase;\n"
    "    int a = int(f) % count;\n"
    "    float t = fract(f);\n"
    "    mat4 skin = skin_at(a);\n"
    "    if (t > 0.0) skin = (1.0-t)*skin + t*skin_at((a+1) % count);\n"
    "    vec3 p = (skin * vec4(a_position, 1.0)).xyz;\n"
    "    mat3 basis = mat3(skin);\n"
    "    v_normal = a_normal;\n"
    "    if (abs(determinant(basis)) > 1e-8)\n"
    "        v_normal = transpose(inverse(basis)) * a_normal;\n"
    "    float c = cos(a_root_yaw.w), s = sin(a_root_yaw.w);\n"
    "    mat2 turn = mat2(c, -s, s, c);\n"
    "    v_normal.xz = turn * v_normal.xz;\n"
    "    p.xz = turn * p.xz;\n"
    "    vec4 world = vec4(a_root_yaw.xyz + p*a_scale_tint.x, 1.0);\n"
    "    gl_Position = u_view_proj * world;\n"
    "    v_world = world.xyz;\n"
    "    v_shadow = (u_shadow_clip * world).xyz * 0.5 + 0.5;\n"
    "    v_tint = a_scale_tint.yzw;\n"
    "    v_uv = a_uv;\n"
    "}\n";

/* Check dimensions before inspecting any borrowed matrices. */
static crowd_status_t crowd_check(crowd_desc_t desc);

/* Require a finite affine transform for every joint. */
static bool crowd_is_affine(const mat4_t *matrix);

/* Build the immutable atlas and resolve the uniforms used every frame. */
static crowd_status_t crowd_upload(crowd_t *group, const mat4_t *matrices);

/* Attach borrowed vertex streams to our private array and leave the mesh VAO unchanged. */
static void crowd_bind_layout(const crowd_t *group);

/* Add one per-actor float attribute to the current private array. */
static void crowd_attribute(GLuint slot, GLint size, size_t offset);

/* Reject invalid placements before replacing the previous buffer. */
static bool crowd_is_valid(const crowd_actor_t *actor, float frames);

/* Submit opaque geometry with shared instance lighting in the active view. */
static void crowd_draw(const crowd_t *group, renderer_t *renderer,
                       const render_crowd_view_t *view);

crowd_status_t crowd_create(crowd_t **out, crowd_desc_t desc)
{
    if (!out || *out)
        return CROWD_ERR_ARG;
    crowd_status_t checked = crowd_check(desc);
    if (checked != CROWD_OK)
        return checked;
    crowd_t *group = calloc(1, sizeof(*group));
    if (!group)
        return CROWD_ERR_ALLOC;
    group->mesh = desc.mesh;
    group->albedo = desc.albedo;
    group->frames = (float)(desc.matrix_count / desc.mesh.joint_count);
    group->fog_per_m = desc.fog_per_m;
    group->draw = crowd_draw;
    crowd_status_t uploaded = crowd_upload(group, desc.matrices);
    if (uploaded != CROWD_OK) {
        crowd_destroy(group);
        return uploaded;
    }
    *out = group;
    return CROWD_OK;
}

crowd_status_t crowd_set_actors(crowd_t *group, const crowd_actor_t *actors, size_t count)
{
    if (!group || (count && !actors))
        return CROWD_ERR_ARG;
    if (count > INT32_MAX || count > (size_t)PTRDIFF_MAX / sizeof(*actors))
        return CROWD_ERR_LIMIT;
    for (size_t i = 0; i < count; ++i)
        if (!crowd_is_valid(&actors[i], group->frames))
            return CROWD_ERR_ARG;
    group->revision++;
    group->count = 0;
    if (!count)
        return CROWD_OK;
    glBindBuffer(GL_ARRAY_BUFFER, group->actors);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(*actors)), actors, GL_DYNAMIC_DRAW);
    if (!render_device_is_ok())
        return CROWD_ERR_GL;
    group->count = count;
    return CROWD_OK;
}

crowd_status_t crowd_seek(crowd_t *group, float frame)
{
    if (!group || !isfinite(frame))
        return CROWD_ERR_ARG;
    group->frame = fmodf(frame, group->frames);
    if (group->frame < 0)
        group->frame += group->frames;
    return CROWD_OK;
}

void crowd_destroy(crowd_t *group)
{
    if (!group)
        return;
    glDeleteVertexArrays(1, &group->vao);
    glDeleteBuffers(1, &group->actors);
    glDeleteTextures(1, &group->atlas);
    shader_deinit(&group->shader);
    free(group);
}

static crowd_status_t crowd_check(crowd_desc_t desc)
{
    mesh_t mesh = desc.mesh;
    if (!mesh_is_live(mesh) || !mesh.vbo || !mesh.ebo || !mesh.skin_vbo || mesh.index_count <= 0 ||
        !mesh.joint_count || !desc.matrices || !desc.matrix_count ||
        desc.matrix_count % mesh.joint_count || !desc.albedo.id ||
        desc.albedo.width_px <= 0 || desc.albedo.height_px <= 0 ||
        !isfinite(desc.fog_per_m) || desc.fog_per_m < 0)
        return CROWD_ERR_ARG;
    GLint limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    if (limit <= 0)
        return CROWD_ERR_GL;
    if (mesh.joint_count > (size_t)limit / MAT_ORDER ||
        desc.matrix_count / mesh.joint_count > (size_t)limit ||
        desc.matrix_count > (size_t)PTRDIFF_MAX / sizeof(mat4_t))
        return CROWD_ERR_LIMIT;
    for (size_t i = 0; i < desc.matrix_count; ++i)
        if (!crowd_is_affine(&desc.matrices[i]))
            return CROWD_ERR_ARG;
    return CROWD_OK;
}

static bool crowd_is_affine(const mat4_t *matrix)
{
    for (size_t i = 0; i < MAT_FLOATS; ++i) {
        float value = matrix->m[i];
        if (!isfinite(value))
            return false;
        if ((i + 1) % MAT_ORDER == 0 && value != (float)(i + 1 == MAT_FLOATS))
            return false;
    }
    return true;
}

static crowd_status_t crowd_upload(crowd_t *group, const mat4_t *matrices)
{
    assert(group && matrices);
    shader_status_t built = shader_build(&group->shader, CROWD_VERTEX, GLSL_INSTANCE_FRAG);
    if (built != SHADER_OK)
        return CROWD_ERR_SHADER;
    glGenVertexArrays(1, &group->vao);
    glGenBuffers(1, &group->actors);
    glGenTextures(1, &group->atlas);
    if (!group->vao || !group->actors || !group->atlas)
        return CROWD_ERR_GL;
    crowd_bind_layout(group);
    glActiveTexture(GL_TEXTURE0 + CROWD_ATLAS_UNIT);
    glBindTexture(GL_TEXTURE_2D, group->atlas);
    GLsizei width = (GLsizei)(group->mesh.joint_count * MAT_ORDER);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, (GLsizei)group->frames,
                 0, GL_RGBA, GL_FLOAT, matrices);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    shader_t shader = group->shader;
    group->view_proj = shader_uniform(shader, "u_view_proj");
    group->playback = shader_uniform(shader, "u_frame");
    group->lighting = render_cache_lighting(shader);
    render_shadow_cache(&group->shadow, shader);
    shader_use(shader);
    glUniform1i(shader_uniform(shader, "u_poses"), CROWD_ATLAS_UNIT);
    glUniform1i(shader_uniform(shader, "u_albedo"), RENDER_UNIT_ALBEDO);
    glUniform1f(shader_uniform(shader, "u_fog_density"), group->fog_per_m);
    glUniform3f(shader_uniform(shader, "u_tint"), 1, 1, 1);
    glUseProgram(0);
    return render_device_is_ok() ? CROWD_OK : CROWD_ERR_GL;
}

static void crowd_bind_layout(const crowd_t *group)
{
    glBindVertexArray(group->vao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, group->mesh.ebo);
    glBindBuffer(GL_ARRAY_BUFFER, group->mesh.vbo);
    mesh_bind_attribs(group->mesh.split_vertices);
    glBindBuffer(GL_ARRAY_BUFFER, group->mesh.skin_vbo);
    mesh_bind_influences();
    glBindBuffer(GL_ARRAY_BUFFER, group->actors);
    crowd_attribute(CROWD_ROOT, CROWD_COMPONENTS, offsetof(crowd_actor_t, root.position));
    crowd_attribute(CROWD_SCALE, CROWD_COMPONENTS, offsetof(crowd_actor_t, root.scale));
    crowd_attribute(CROWD_PHASE, 1, offsetof(crowd_actor_t, phase));
    glBindVertexArray(0);
}

static void crowd_attribute(GLuint slot, GLint size, size_t offset)
{
    glEnableVertexAttribArray(slot);
    glVertexAttribPointer(slot, size, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(crowd_actor_t),
                          (const void *)offset);
    glVertexAttribDivisor(slot, 1);
}

static bool crowd_is_valid(const crowd_actor_t *actor, float frames)
{
    const instance_t *root = &actor->root;
    vec3_t p = root->position;
    vec3_t tint = root->tint;
    return isfinite(p.x) && isfinite(p.y) && isfinite(p.z) && isfinite(root->yaw_rad) &&
           isfinite(root->scale) && root->scale > 0 && isfinite(tint.x) && isfinite(tint.y) &&
           isfinite(tint.z) && actor->phase >= 0 && actor->phase < frames;
}

static void crowd_draw(const crowd_t *group, renderer_t *renderer,
                       const render_crowd_view_t *view)
{
    assert(group && group->count && renderer && view);
    render_bind_program(renderer, group->shader);
    glUniformMatrix4fv(group->view_proj, 1, GL_FALSE, view->view_proj.m);
    glUniform1f(group->playback, group->frame);
    render_bind_lighting(&group->lighting, view->pass, view->day);
    render_shadow_bind(renderer, &group->shadow, view->pass->env.shadow);
    if (view->pass->env.shadow.strength > 0)
        glUniformMatrix4fv(group->shadow.clip, 1, GL_FALSE, renderer->shadow_clip.m);
    glActiveTexture(GL_TEXTURE0 + CROWD_ATLAS_UNIT);
    render_bind_texture(renderer, GL_TEXTURE_2D, group->atlas);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
    render_bind_texture(renderer, GL_TEXTURE_2D, group->albedo.id);
    glBindVertexArray(group->vao);
#ifdef NN3D_DRAW_TRACE
    render_trace_begin(renderer, RENDER_TRACE_CROWD, group->vao, NN_REF_NONE);
#endif
    glDrawElementsInstanced(GL_TRIANGLES, group->mesh.index_count, GL_UNSIGNED_INT, NULL,
                            (GLsizei)group->count);
#ifdef NN3D_DRAW_TRACE
    render_trace_end(renderer);
#endif
    glBindVertexArray(0);
    render_count_instances(renderer, group->mesh, group->count);
}
