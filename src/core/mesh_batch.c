/* Combine compatible static parts once, before uploading their shared drawable. */
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/mesh_batch.h"

enum {
    BATCH_VERTEX_FLOATS = 12,
    BATCH_SLOTS_PER_VERTEX = 2,
    BATCH_AXES = 3
};

_Static_assert(sizeof(mesh_vertex_t) == BATCH_VERTEX_FLOATS * sizeof(float),
               "exact vertex keys must not contain padding");

typedef struct {
    mesh_cpu_t mesh;
    uint32_t *slots; /* Zero or the vertex index plus one. */
    size_t capacity;
} batch_builder_t;

typedef struct {
    mat4_t model;
    mat4_t normal;
    float sign;
} batch_transform_t;

/* Bound the output sizes of the first compatible run before any allocation. */
static mesh_status_t batch_plan(batch_builder_t *batch, size_t *run, const mesh_part_t *parts,
                                size_t count);

/* Fill the owned index and vertex arrays for one rigid part in source order. */
static mesh_status_t batch_append(batch_builder_t *batch, const mesh_part_t *part);

/* Mirror the mesh vertex shader's affine transform and tangent handedness. */
static bool batch_transform(batch_transform_t *out, mat4_t model);

/* Transform the vertex, rejecting non-finite attributes and collapsed normals. */
static bool batch_vertex(mesh_vertex_t *v, const batch_transform_t *transform);

/* Resolve collisions with full byte equality, preserving signed zero and hard edges. */
static uint32_t batch_index(batch_builder_t *batch, const mesh_vertex_t *v);

mesh_status_t mesh_batch_next(mesh_cpu_t *out, size_t *used, const mesh_part_t *parts,
                              size_t count)
{
    if (!out || !used || !parts || !count || out->vertices || out->indices ||
        out->vertex_count || out->index_count || !parts->texture.id ||
        !scene_is_material_valid(parts->material) || parts->material->blend == SCENE_BLENDED)
        return MESH_ERR_ARG;
    if (count > PTRDIFF_MAX / sizeof(*parts))
        return MESH_ERR_LIMIT;
    batch_builder_t batch = {0};
    size_t run = 0;
    mesh_status_t status = batch_plan(&batch, &run, parts, count);
    if (status != MESH_OK)
        return status;
    mesh_cpu_t *mesh = &batch.mesh;
    mesh->vertices = malloc(mesh->vertex_count * sizeof(*mesh->vertices));
    mesh->indices = malloc(mesh->index_count * sizeof(*mesh->indices));
    batch.slots = calloc(batch.capacity, sizeof(*batch.slots));
    if (!mesh->vertices || !mesh->indices || !batch.slots)
        status = MESH_ERR_ALLOC;
    mesh->vertex_count = 0;
    mesh->index_count = 0;
    for (size_t i = 0; i < run && status == MESH_OK; ++i)
        status = batch_append(&batch, parts + i);
    free(batch.slots);
    if (status != MESH_OK) {
        mesh_cpu_deinit(mesh);
        return status;
    }
    *out = *mesh;
    *used = run;
    return MESH_OK;
}

static mesh_status_t batch_plan(batch_builder_t *batch, size_t *run, const mesh_part_t *parts,
                                size_t count)
{
    assert(batch && run && parts && count);
    mesh_cpu_t *mesh = &batch->mesh;
    for (; *run < count; ++*run) {
        const mesh_part_t *part = parts + *run;
        if (part->material != parts->material || part->texture.id != parts->texture.id)
            break;
        const mesh_cpu_t *src = part->mesh;
        if (!src || !src->vertices || !src->indices || !src->vertex_count || !src->index_count)
            return MESH_ERR_ARG;
        if (src->index_count > INT32_MAX - mesh->index_count ||
            src->vertex_count > PTRDIFF_MAX / sizeof(*src->vertices))
            return MESH_ERR_LIMIT;
        if (src->index_count % MESH_TRIANGLE_CORNERS)
            return MESH_ERR_ARG;
        mesh->index_count += src->index_count;
        mesh->vertex_count += src->vertex_count < src->index_count ?
                              src->vertex_count : src->index_count;
    }
    if (mesh->vertex_count > PTRDIFF_MAX / sizeof(*mesh->vertices) ||
        mesh->index_count > PTRDIFF_MAX / sizeof(*mesh->indices))
        return MESH_ERR_LIMIT;
    batch->capacity = mesh->vertex_count * BATCH_SLOTS_PER_VERTEX;
    return MESH_OK;
}

static mesh_status_t batch_append(batch_builder_t *batch, const mesh_part_t *part)
{
    assert(batch && part && part->mesh);
    batch_transform_t transform;
    if (!batch_transform(&transform, part->local))
        return MESH_ERR_ARG;
    const mesh_cpu_t *src = part->mesh;
    for (size_t i = 0; i < src->index_count; ++i) {
        uint32_t index = src->indices[i];
        if (index >= src->vertex_count)
            return MESH_ERR_ARG;
        mesh_vertex_t v = src->vertices[index];
        if (!batch_vertex(&v, &transform))
            return MESH_ERR_ARG;
        batch->mesh.indices[batch->mesh.index_count++] = batch_index(batch, &v);
    }
    return MESH_OK;
}

static bool batch_transform(batch_transform_t *out, mat4_t model)
{
    assert(out);
    for (size_t i = 0; i < MAT_FLOATS; ++i) {
        if (!isfinite(model.m[i]))
            return false;
        if (i % MAT_ORDER == MAT_ORDER - 1 && model.m[i] != (i == MAT_FLOATS - 1 ? 1 : 0))
            return false;
    }
    vec3_t cross = vec_cross(mat_right(model), mat_up_axis(model));
    float det = -vec_dot(cross, mat_forward(model));
    float normal[MAT_NORMAL_FLOATS];
    if (!isfinite(det) || mat_normal(normal, MAT_NORMAL_FLOATS, model) != MAT_OK)
        return false;
    out->model = model;
    out->sign = det < 0 ? -1 : 1;
    out->normal = mat_identity();
    for (size_t i = 0; i < MAT_NORMAL_FLOATS; ++i)
        out->normal.m[(i / BATCH_AXES) * MAT_ORDER + i % BATCH_AXES] = normal[i];
    return true;
}

static bool batch_vertex(mesh_vertex_t *v, const batch_transform_t *transform)
{
    assert(v && transform);
    vec3_t p = mat_mul_point(transform->model, vec_make(v->px, v->py, v->pz));
    vec3_t n = mat_mul_dir(transform->normal, vec_make(v->nx, v->ny, v->nz));
    mesh_tangent_t t = v->tangent;
    vec3_t tangent = mat_mul_dir(transform->model, vec_make(t.x, t.y, t.z));
    /* Preserve lengths until fragment interpolation, just like the original shader. */
    if (!isfinite(vec_dot(p, p)) || !isfinite(vec_dot(n, n)) || vec_dot(n, n) == 0 ||
        !isfinite(vec_dot(tangent, tangent)) || !isfinite(t.w) || !isfinite(v->u) ||
        !isfinite(v->v))
        return false;
    *v = (mesh_vertex_t){
        .px = p.x, .py = p.y, .pz = p.z, .nx = n.x, .ny = n.y, .nz = n.z,
        .u = v->u, .v = v->v,
        .tangent = {tangent.x, tangent.y, tangent.z, t.w * transform->sign}
    };
    return true;
}

static uint32_t batch_index(batch_builder_t *batch, const mesh_vertex_t *v)
{
    static const uint32_t basis = 2166136261u;
    static const uint32_t prime = 16777619u;
    assert(batch && batch->capacity && v);
    const unsigned char *bytes = (const unsigned char *)v;
    uint32_t hash = basis;
    for (size_t i = 0; i < sizeof(*v); ++i)
        hash = (hash ^ bytes[i]) * prime;
    size_t slot = hash % batch->capacity;
    mesh_cpu_t *mesh = &batch->mesh;
    while (batch->slots[slot]) {
        uint32_t index = batch->slots[slot] - 1;
        if (!memcmp(mesh->vertices + index, v, sizeof(*v)))
            return index;
        slot = (slot + 1) % batch->capacity;
    }
    uint32_t index = (uint32_t)mesh->vertex_count++;
    mesh->vertices[index] = *v;
    batch->slots[slot] = index + 1;
    return index;
}
