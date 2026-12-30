/* mesh_gpu.c: owns the vertex array and buffers of an uploaded mesh. */

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>

#include "../meshlets.h"
#include "gl.h"
#include "mesh_layout.h"
#include "nn3d/mesh_gpu.h"

enum {
    MESH_ATTRIB_POSITION = 0,
    MESH_ATTRIB_NORMAL = 1,
    MESH_ATTRIB_UV = 2,
    MESH_ATTRIB_TANGENT = 3,
    MESH_TANGENT_FLOATS = 4,
    MESH_ATTRIB_JOINTS = 4,
    MESH_ATTRIB_WEIGHTS = 5,
    MESH_POSITION_FLOATS = 3,
    MESH_UV_FLOATS = 2
};

/* Attaches the validated influence stream to a live mesh. */
static mesh_status_t mesh_bind_skin(mesh_t *mesh, const anim_weights_t *weights, size_t count);

/* Deletes any non-zero buffer names. */
static void mesh_delete_names(uint32_t vao, uint32_t vbo, uint32_t ebo);

mesh_status_t mesh_upload(mesh_t *out_mesh, const mesh_cpu_t *cpu)
{
    if (out_mesh == NULL || cpu == NULL)
        return MESH_ERR_ARG;
    if (cpu->vertices == NULL || cpu->indices == NULL)
        return MESH_ERR_ARG;
    if (cpu->vertex_count == 0 || cpu->index_count == 0)
        return MESH_ERR_ARG;
    if (cpu->index_count > (size_t)INT32_MAX)
        return MESH_ERR_LIMIT;
    *out_mesh = mesh_empty();
    return mesh_create_buffers(out_mesh, cpu);
}

mesh_status_t mesh_upload_meshlets(mesh_t *out_mesh, const mesh_cpu_t *cpu,
                                   size_t max_draws)
{
    if (!out_mesh)
        return MESH_ERR_ARG;
    meshlet_set_t *set = NULL;
    mesh_status_t status = meshlet_create(&set, cpu, max_draws);
    if (status != MESH_OK)
        return status;
    status = mesh_upload(out_mesh, cpu);
    if (status != MESH_OK) {
        meshlet_destroy(set);
        return status;
    }
    out_mesh->meshlets = set;
    return MESH_OK;
}

mesh_status_t mesh_upload_skin(mesh_t *out_mesh, const mesh_cpu_t *cpu,
                               const anim_weights_t *weights, size_t joint_count)
{
    if (out_mesh == NULL || cpu == NULL || weights == NULL || joint_count == 0 ||
        cpu->vertex_count == 0 || cpu->vertices == NULL || cpu->indices == NULL)
        return MESH_ERR_ARG;
    if (cpu->vertex_count > PTRDIFF_MAX / sizeof(*weights) ||
        cpu->vertex_count > PTRDIFF_MAX / sizeof(*cpu->vertices))
        return MESH_ERR_LIMIT;
    *out_mesh = mesh_empty();
    anim_weights_t *copy = malloc(cpu->vertex_count * sizeof(*copy));
    if (copy == NULL)
        return MESH_ERR_ALLOC;
    for (size_t i = 0; i < cpu->vertex_count; i++) {
        copy[i] = weights[i];
        if (anim_normalize_weights(&copy[i], joint_count) != ANIM_OK) {
            free(copy);
            return MESH_ERR_ARG;
        }
    }
    mesh_status_t status = mesh_upload(out_mesh, cpu);
    if (status == MESH_OK) {
        status = mesh_bind_skin(out_mesh, copy, cpu->vertex_count);
        if (status == MESH_OK)
            out_mesh->joint_count = joint_count;
        else
            mesh_deinit(out_mesh);
    }
    free(copy);
    return status;
}

void mesh_draw(mesh_t mesh)
{
    assert(mesh.vao != 0);
    assert(mesh.index_count > 0);
    glBindVertexArray((GLuint)mesh.vao);
    glDrawElements(GL_TRIANGLES, (GLsizei)mesh.index_count, GL_UNSIGNED_INT, 0);
}

void mesh_deinit(mesh_t *mesh)
{
    if (mesh == NULL)
        return;
    meshlet_destroy(mesh->meshlets);
    mesh_delete_names(mesh->vao, mesh->vbo, mesh->ebo);
    if (mesh->skin_vbo != 0)
        glDeleteBuffers(1, &mesh->skin_vbo);
    *mesh = mesh_empty();
}

void mesh_bind_attribs(uint32_t split_vertices)
{
    GLsizei stride = split_vertices ? MESH_SECTION_BYTES : (GLsizei)sizeof(mesh_vertex_t);
    size_t uv = (split_vertices ? (size_t)split_vertices : 1) * MESH_SECTION_BYTES;
    size_t tangent = uv + offsetof(mesh_vertex_t, tangent) - offsetof(mesh_vertex_t, u);

    glEnableVertexAttribArray(MESH_ATTRIB_POSITION);
    glVertexAttribPointer(MESH_ATTRIB_POSITION, MESH_POSITION_FLOATS, GL_FLOAT, GL_FALSE, stride,
                          (void *)offsetof(mesh_vertex_t, px));
    glEnableVertexAttribArray(MESH_ATTRIB_NORMAL);
    glVertexAttribPointer(MESH_ATTRIB_NORMAL, MESH_POSITION_FLOATS, GL_FLOAT, GL_FALSE, stride,
                          (void *)offsetof(mesh_vertex_t, nx));
    glEnableVertexAttribArray(MESH_ATTRIB_UV);
    glVertexAttribPointer(MESH_ATTRIB_UV, MESH_UV_FLOATS, GL_FLOAT, GL_FALSE, stride,
                          (void *)uv);
    glEnableVertexAttribArray(MESH_ATTRIB_TANGENT);
    glVertexAttribPointer(MESH_ATTRIB_TANGENT, MESH_TANGENT_FLOATS, GL_FLOAT, GL_FALSE, stride,
                          (void *)tangent);
}

mesh_status_t mesh_create_buffers(mesh_t *out_mesh, const mesh_cpu_t *cpu)
{
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;

    glGenVertexArrays(1, &vao);
    if (vao == 0)
        return MESH_ERR_GL;
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ebo);
    if (vbo == 0 || ebo == 0) {
        mesh_delete_names((uint32_t)vao, (uint32_t)vbo, (uint32_t)ebo);
        return MESH_ERR_GL;
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(cpu->vertex_count * sizeof(mesh_vertex_t)),
                 cpu->vertices, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(cpu->index_count * sizeof(uint32_t)),
                 cpu->indices, GL_STATIC_DRAW);
    out_mesh->split_vertices = cpu->vertices ? 0 : (uint32_t)cpu->vertex_count;
    mesh_bind_attribs(out_mesh->split_vertices);
    glBindVertexArray(0);
    out_mesh->radius_m = mesh_radius(cpu);
    out_mesh->vao = (uint32_t)vao;
    out_mesh->vbo = (uint32_t)vbo;
    out_mesh->ebo = (uint32_t)ebo;
    out_mesh->index_count = (int32_t)cpu->index_count;
    out_mesh->sequential = cpu->indices && cpu->index_count <= cpu->vertex_count;
    for (size_t i = 0; out_mesh->sequential && i < cpu->index_count; ++i)
        out_mesh->sequential = cpu->indices[i] == i;
    assert(out_mesh->index_count > 0);
    return MESH_OK;
}

static mesh_status_t mesh_bind_skin(mesh_t *mesh, const anim_weights_t *weights, size_t count)
{
    assert(mesh && mesh->vao && weights && count);
    GLuint name = 0;
    glGenBuffers(1, &name);
    if (name == 0)
        return MESH_ERR_GL;
    mesh->skin_vbo = (uint32_t)name;
    glBindVertexArray(mesh->vao);
    glBindBuffer(GL_ARRAY_BUFFER, name);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(*weights)), weights, GL_STATIC_DRAW);
    mesh_bind_influences();
    glBindVertexArray(0);
    return MESH_OK;
}

void mesh_bind_influences(void)
{
    GLsizei stride = (GLsizei)sizeof(anim_weights_t);
    glEnableVertexAttribArray(MESH_ATTRIB_JOINTS);
    glVertexAttribPointer(MESH_ATTRIB_JOINTS, ANIM_INFLUENCES, GL_UNSIGNED_SHORT, GL_FALSE,
                          stride, (void *)offsetof(anim_weights_t, joints));
    glEnableVertexAttribArray(MESH_ATTRIB_WEIGHTS);
    glVertexAttribPointer(MESH_ATTRIB_WEIGHTS, ANIM_INFLUENCES, GL_FLOAT, GL_FALSE,
                          stride, (void *)offsetof(anim_weights_t, weights));
}

static void mesh_delete_names(uint32_t vao, uint32_t vbo, uint32_t ebo)
{
    GLuint name = 0;

    if (ebo != 0) {
        name = (GLuint)ebo;
        glDeleteBuffers(1, &name);
    }
    if (vbo != 0) {
        name = (GLuint)vbo;
        glDeleteBuffers(1, &name);
    }
    if (vao != 0) {
        name = (GLuint)vao;
        glDeleteVertexArrays(1, &name);
    }
}
