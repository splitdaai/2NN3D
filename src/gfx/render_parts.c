/* Stream differently tinted meshes into one rigid draw, retaining no CPU vertices. */
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl.h"
#include "mesh_layout.h"
#include "render_instances.h"

typedef struct {
    float scale;
    vec3_t tint;
} part_color_t;

_Static_assert(sizeof(part_color_t) <= MESH_SECTION_BYTES, "shared scratch fits tints");
_Static_assert(sizeof(part_color_t) == INSTANCE_COMPONENTS * sizeof(float), "scale and RGB");

/* Upload an exact slice of the three final buffers. Reuse scratch after the index copy. */
static void parts_write(const render_parts_t *parts, const mesh_cpu_t *mesh, vec3_t tint,
                        void *scratch);

render_status_t render_parts_init(render_parts_t *parts, size_t vertices, size_t indices)
{
    if (!parts || parts->mesh.vao || parts->tints || !vertices || !indices ||
        indices % MESH_TRIANGLE_CORNERS)
        return RENDER_ERR_ARG;
    if (vertices > UINT32_MAX || indices > INT32_MAX ||
        vertices > (size_t)PTRDIFF_MAX / sizeof(mesh_vertex_t) ||
        indices > (size_t)PTRDIFF_MAX / sizeof(uint32_t))
        return RENDER_ERR_LIMIT;
    mesh_cpu_t layout = {.vertex_count = vertices, .index_count = indices};
    if (mesh_create_buffers(&parts->mesh, &layout) != MESH_OK)
        return RENDER_ERR_GL;
    glGenBuffers(1, &parts->tints);
    if (parts->tints) {
        glBindBuffer(GL_ARRAY_BUFFER, parts->tints);
        GLsizeiptr bytes = (GLsizeiptr)(vertices * sizeof(part_color_t));
        glBufferData(GL_ARRAY_BUFFER, bytes, NULL, GL_STATIC_DRAW);
    }
    if (!render_device_is_ok() || !parts->tints) {
        render_parts_deinit(parts);
        return RENDER_ERR_GL;
    }
    parts->capacity = vertices;
    return RENDER_OK;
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

render_status_t render_parts_append(render_parts_t *parts, const mesh_cpu_t *mesh, vec3_t tint)
{
    if (!parts || !parts->tints || !mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertex_count || !mesh->index_count || mesh->index_count % MESH_TRIANGLE_CORNERS ||
        !isfinite(tint.x) || !isfinite(tint.y) || !isfinite(tint.z) ||
        tint.x < 0 || tint.y < 0 || tint.z < 0)
        return RENDER_ERR_ARG;
    if (mesh->vertex_count > parts->capacity - parts->vertices ||
        mesh->index_count > (size_t)parts->mesh.index_count - parts->indices)
        return RENDER_ERR_LIMIT;
    if (!render_positions_valid(mesh))
        return RENDER_ERR_ARG;
    size_t section = mesh->vertex_count * MESH_SECTION_BYTES;
    size_t bytes = mesh->index_count * sizeof(uint32_t);
    uint32_t *scratch = malloc(bytes > section ? bytes : section);
    if (!scratch)
        return RENDER_ERR_LIMIT;
    for (size_t i = 0; i < mesh->index_count; i++) {
        if (mesh->indices[i] >= mesh->vertex_count) {
            free(scratch);
            return RENDER_ERR_ARG;
        }
        scratch[i] = (uint32_t)parts->vertices + mesh->indices[i];
    }
    parts_write(parts, mesh, tint, scratch);
    free(scratch);
    if (!render_device_is_ok())
        return RENDER_ERR_GL;
    parts->mesh.radius_m = fmaxf(parts->mesh.radius_m, mesh_radius(mesh));
    parts->vertices += mesh->vertex_count;
    parts->indices += mesh->index_count;
    return RENDER_OK;
}

render_status_t render_parts_drawable(render_parts_t *parts, mesh_t *out)
{
    if (!parts || !parts->tints || !out || mesh_is_live(*out) ||
        parts->vertices != parts->capacity || parts->indices != (size_t)parts->mesh.index_count)
        return RENDER_ERR_ARG;
    if (!parts->mesh.part_tints) {
        glBindVertexArray(parts->mesh.vao);
        glBindBuffer(GL_ARRAY_BUFFER, parts->tints);
        glEnableVertexAttribArray(INSTANCE_SCALE);
        glVertexAttribPointer(INSTANCE_SCALE, INSTANCE_COMPONENTS, GL_FLOAT, GL_FALSE, 0, NULL);
        glBindVertexArray(0);
        if (!render_device_is_ok())
            return RENDER_ERR_GL;
        parts->mesh.part_tints = true;
    }
    *out = parts->mesh;
    return RENDER_OK;
}

#ifndef NN3D_NO_INSTANCES
render_status_t render_parts_finish(render_parts_t *parts, render_resident_t *out,
                                    const instance_t *root)
{
    if (!parts || !parts->tints || parts->mesh.part_tints || parts->vertices != parts->capacity ||
        parts->indices != (size_t)parts->mesh.index_count || !root || !render_is_part_pose(*root) ||
        !out || out->vao || out->vbo || out->part_tints)
        return RENDER_ERR_ARG;
    render_status_t status = render_resident_upload(out, parts->mesh, root, 1);
    if (status != RENDER_OK)
        return status;
    glBindVertexArray(out->vao);
    glBindBuffer(GL_ARRAY_BUFFER, parts->tints);
    GLsizei stride = (GLsizei)sizeof(part_color_t);
    glVertexAttribPointer(INSTANCE_SCALE, 1, GL_FLOAT, GL_FALSE, stride, NULL);
    glVertexAttribPointer(INSTANCE_TINT, INSTANCE_RGB, GL_FLOAT, GL_FALSE, stride,
                          (const void *)offsetof(part_color_t, tint));
    glVertexAttribDivisor(INSTANCE_SCALE, 0);
    glVertexAttribDivisor(INSTANCE_TINT, 0);
    glBindVertexArray(0);
    if (!render_device_is_ok()) {
        render_resident_deinit(out);
        return RENDER_ERR_GL;
    }
    out->owns_mesh = true;
    out->part_tints = parts->tints;
    *parts = (render_parts_t){0};
    return RENDER_OK;
}
#endif

void render_parts_deinit(render_parts_t *parts)
{
    if (!parts)
        return;
    if (parts->tints)
        glDeleteBuffers(1, &parts->tints);
    mesh_deinit(&parts->mesh);
    *parts = (render_parts_t){0};
}

static void parts_write(const render_parts_t *parts, const mesh_cpu_t *mesh, vec3_t tint,
                        void *scratch)
{
    glBindVertexArray(parts->mesh.vao);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)(parts->indices * sizeof(uint32_t)),
                    (GLsizeiptr)(mesh->index_count * sizeof(uint32_t)), scratch);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, parts->mesh.vbo);
    /* Keep position and normal adjacent for colour-only rendering. Preserve all UV and
     * tangent bits in the second half for textured or fully lit passes. */
    uint8_t *packed = scratch;
    for (size_t half = 0; half < 2; half++) {
        for (size_t i = 0; i < mesh->vertex_count; i++) {
            const uint8_t *src = (const uint8_t *)&mesh->vertices[i];
            memcpy(packed + i * MESH_SECTION_BYTES, src + half * MESH_SECTION_BYTES,
                   MESH_SECTION_BYTES);
        }
        size_t offset = (parts->vertices + half * parts->capacity) * MESH_SECTION_BYTES;
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)offset,
                        (GLsizeiptr)(mesh->vertex_count * MESH_SECTION_BYTES), packed);
    }
    part_color_t *colors = scratch;
    for (size_t i = 0; i < mesh->vertex_count; i++)
        colors[i] = (part_color_t){.scale = 1, .tint = tint};
    glBindBuffer(GL_ARRAY_BUFFER, parts->tints);
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(parts->vertices * sizeof(*colors)),
                    (GLsizeiptr)(mesh->vertex_count * sizeof(*colors)), colors);
}
