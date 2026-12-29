/* Optional index sharing for opaque instances with a constant normal per triangle. */
#include <assert.h>
#include <math.h>
#include <string.h>

#include "gl.h"
#include "nn3d/mesh_gpu.h"
#include "render_instances.h"

_Static_assert(offsetof(mesh_vertex_t, nx) == sizeof(vec3_t), "packed positions");
_Static_assert(offsetof(mesh_vertex_t, u) - offsetof(mesh_vertex_t, nx) == sizeof(vec3_t),
               "packed normals");

/* Validate each corner and prove whether the three normals always agree exactly. */
static bool render_mesh_corners(const mesh_cpu_t *mesh, bool *faceted);

#ifdef __EMSCRIPTEN__
/* Bound setup cost and scratch space. Larger meshes keep their original indices. */
enum { FACE_VERTICES = 256, FACE_INDICES = 1024 };

/* Prefer a corner already needed for its normal, then any earlier matching position. */
static uint32_t render_face_pick(const mesh_cpu_t *mesh, size_t vertex);

/* Attach an optional second element buffer, leaving the original bound on return. */
static void render_face_indices(render_resident_t *out, const mesh_cpu_t *mesh);
#endif

render_status_t render_resident_init_mesh(render_resident_t *out, const mesh_cpu_t *source,
                                         const instance_t *items, size_t count)
{
    if (!out || out->vao || out->vbo || out->part_tints || !source || !source->vertices ||
        !source->indices || !source->vertex_count || !source->index_count ||
        source->index_count % MESH_TRIANGLE_CORNERS || !items || !count)
        return RENDER_ERR_ARG;
    if (count > INT32_MAX || count > (size_t)PTRDIFF_MAX / sizeof(*items) ||
        source->vertex_count > (size_t)PTRDIFF_MAX / sizeof(*source->vertices) ||
        source->index_count > (size_t)PTRDIFF_MAX / sizeof(*source->indices) ||
        source->index_count > INT32_MAX)
        return RENDER_ERR_LIMIT;
    bool faceted = true;
    if (!render_positions_valid(source) || !render_mesh_corners(source, &faceted))
        return RENDER_ERR_ARG;
    mesh_t mesh = {0};
    if (mesh_upload(&mesh, source) != MESH_OK)
        return RENDER_ERR_GL;
    render_status_t status = render_resident_upload(out, mesh, items, count);
    if (status != RENDER_OK) {
        mesh_deinit(&mesh);
        return status;
    }
    out->owns_mesh = true;
    out->faceted = faceted;
#ifdef __EMSCRIPTEN__
    if (faceted && count > 1 && source->vertex_count <= FACE_VERTICES &&
        source->index_count <= FACE_INDICES)
        render_face_indices(out, source);
#endif
    return RENDER_OK;
}

static bool render_mesh_corners(const mesh_cpu_t *mesh, bool *faceted)
{
    assert(mesh && faceted);
    for (size_t i = 0; i < mesh->index_count; i++) {
        uint32_t index = mesh->indices[i];
        if (index >= mesh->vertex_count)
            return false;
        if (!*faceted)
            continue;
        const mesh_vertex_t *v = &mesh->vertices[index];
        uint32_t start = mesh->indices[i - i % MESH_TRIANGLE_CORNERS];
        const uint8_t *normal = (const uint8_t *)v + offsetof(mesh_vertex_t, nx);
        const uint8_t *first = (const uint8_t *)(mesh->vertices + start);
        if (!isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz) ||
            (v->nx == 0 && v->ny == 0 && v->nz == 0) ||
            memcmp(normal, first + offsetof(mesh_vertex_t, nx), sizeof(vec3_t)))
            *faceted = false;
    }
    return true;
}

#ifdef __EMSCRIPTEN__
static uint32_t render_face_pick(const mesh_cpu_t *mesh, size_t vertex)
{
    const mesh_vertex_t *v = mesh->vertices + vertex;
    for (size_t i = MESH_TRIANGLE_CORNERS - 1; i < mesh->index_count; i += MESH_TRIANGLE_CORNERS) {
        uint32_t k = mesh->indices[i];
        if (!memcmp(v, mesh->vertices + k, sizeof(vec3_t)))
            return k;
    }
    for (size_t i = 0; i < vertex; i++)
        if (!memcmp(v, mesh->vertices + i, sizeof(vec3_t)))
            return (uint32_t)i;
    return (uint32_t)vertex;
}

static void render_face_indices(render_resident_t *out, const mesh_cpu_t *mesh)
{
    assert(mesh->vertex_count <= FACE_VERTICES && mesh->index_count <= FACE_INDICES);
    uint32_t pick[FACE_VERTICES], indices[FACE_INDICES];
    for (size_t i = 0; i < mesh->vertex_count; i++)
        pick[i] = render_face_pick(mesh, i);
    /* WebGL 2 takes flat attributes from the last corner. Keep it intact. Only the
     * positions of the other two corners are used by this exact shader variant. */
    bool changed = false;
    for (size_t i = 0; i < mesh->index_count; i++) {
        uint32_t index = mesh->indices[i];
        indices[i] = (i + 1) % MESH_TRIANGLE_CORNERS ? pick[index] : index;
        changed |= indices[i] != index;
    }
    if (!changed)
        return;
    GLuint ebo = 0;
    glGenBuffers(1, &ebo);
    if (ebo) {
        glBindVertexArray(out->vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        GLsizeiptr size = (GLsizeiptr)(mesh->index_count * sizeof(*indices));
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, size, indices, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, out->mesh.ebo);
        glBindVertexArray(0);
    }
    if (render_device_is_ok())
        out->face_ebo = ebo;
    else
        glDeleteBuffers(1, &ebo);
}
#endif
