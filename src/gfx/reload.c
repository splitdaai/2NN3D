/* Stage a complete preview, then replace the live resources together. */
#include <assert.h>
#include <math.h>
#include <string.h>

#include "gl.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/reload.h"

enum { RELOAD_TEXT_BYTES = 256, RELOAD_GLSL_BYTES = 8192, RELOAD_NAME_BYTES = 32 };

/* Read nonempty text without accepting a prefix before an embedded zero. */
static bool reload_read(char *text, size_t capacity, const char *path);

/* Compile against the engine fullscreen vertex shader and verify active uniforms. */
static bool reload_fragment(render_post_t *post, const char *path);

/* Reject active uniforms the post pass cannot safely upload. */
static bool reload_uniform(GLuint program, GLuint index);

/* Reject nonfinite geometry before it reaches the GPU or scene bounds. */
static bool reload_is_finite(const mesh_cpu_t *cpu);

/* Upload a replacement only after decoding the entire mesh. */
static reload_status_t reload_mesh(mesh_t *mesh, const char *path);

reload_status_t reload_files(reload_t *live, reload_paths_t paths)
{
    if (!live || !paths.material || !paths.obj || !paths.fragment)
        return RELOAD_ERR_ARG;
    reload_t next = {0};
    char source[RELOAD_TEXT_BYTES];
    if (!reload_read(source, sizeof(source), paths.material) ||
        reload_material(&next.material, source) != RELOAD_OK)
        return RELOAD_ERR_MATERIAL;
    if (!render_device_is_ok())
        return RELOAD_ERR_GL;
    reload_status_t status = reload_mesh(&next.mesh, paths.obj);
    if (status == RELOAD_OK && !reload_fragment(&next.post, paths.fragment))
        status = RELOAD_ERR_SHADER;
    if (!render_device_is_ok())
        status = RELOAD_ERR_GL;
    if (status != RELOAD_OK) {
        reload_deinit(&next);
        return status;
    }
    reload_deinit(live);
    *live = next;
    return RELOAD_OK;
}

void reload_deinit(reload_t *live)
{
    if (!live)
        return;
    mesh_deinit(&live->mesh);
    render_post_deinit(&live->post);
    *live = (reload_t){0};
}

static bool reload_read(char *text, size_t capacity, const char *path)
{
    assert(text && capacity && path);
    size_t bytes = 0;
    if (host_read_file(text, &bytes, capacity - 1, path) != HOST_OK || !bytes ||
        memchr(text, 0, bytes))
        return false;
    text[bytes] = 0;
    return true;
}

static bool reload_fragment(render_post_t *post, const char *path)
{
    assert(post && path);
    char fragment[RELOAD_GLSL_BYTES];
    if (!reload_read(fragment, sizeof(fragment), path) ||
        render_post_init(post, fragment) != RENDER_OK)
        return false;
    GLuint program = post->shader.program;
    if (post->scene_sampler < 0 || glGetFragDataLocation(program, "f_color") != 0)
        return false;
    GLint count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    for (GLint i = 0; i < count; ++i) {
        if (!reload_uniform(program, (GLuint)i))
            return false;
    }
    return true;
}

static bool reload_uniform(GLuint program, GLuint index)
{
    assert(program);
    char name[RELOAD_NAME_BYTES] = {0};
    GLint size = 0;
    GLenum type = 0;
    glGetActiveUniform(program, index, sizeof(name), NULL, &size, &type, name);
    if (size != 1)
        return false;
    return (strcmp(name, "u_scene") == 0 && type == GL_SAMPLER_2D) ||
           (strcmp(name, "u_time") == 0 && type == GL_FLOAT) ||
           (strcmp(name, "u_resolution") == 0 && type == GL_FLOAT_VEC2);
}

static bool reload_is_finite(const mesh_cpu_t *cpu)
{
    assert(cpu);
    if (!isfinite(mesh_radius(cpu)))
        return false;
    for (size_t i = 0; i < cpu->vertex_count; ++i) {
        const mesh_vertex_t *v = cpu->vertices + i;
        mesh_tangent_t t = v->tangent;
        if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz) ||
            !isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz) ||
            !isfinite(v->u) || !isfinite(v->v) || !isfinite(t.x) ||
            !isfinite(t.y) || !isfinite(t.z) || !isfinite(t.w))
            return false;
    }
    return true;
}

static reload_status_t reload_mesh(mesh_t *mesh, const char *path)
{
    assert(mesh && path);
    mesh_cpu_t cpu = {0};
    if (mesh_cpu_parse_obj(&cpu, path) != MESH_OK)
        return RELOAD_ERR_MESH;
    reload_status_t status = RELOAD_ERR_MESH;
    if (reload_is_finite(&cpu))
        status = mesh_upload(mesh, &cpu) == MESH_OK ? RELOAD_OK : RELOAD_ERR_GL;
    mesh_cpu_deinit(&cpu);
    return status;
}
