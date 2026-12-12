/* mesh_tangent.c: optional tangent frames for indexed CPU meshes. */

#include <math.h>
#include <stdlib.h>

#include "nn3d/mesh.h"
#include "nn3d/vec.h"

enum { TANGENT_CORNERS = 3, TANGENT_LAST = TANGENT_CORNERS - 1 };
static const float TANGENT_AXIS_LIMIT = 0.9f;

typedef struct {
    vec3_t tangent;
    vec3_t bitangent;
} tangent_sum_t;

/* Checks every attribute and index before allocating scratch or touching output. */
static mesh_status_t tangent_validate(const mesh_cpu_t *cpu, size_t capacity);

/* Returns a unit direction, or zero for a zero derivative. */
static vec3_t tangent_unit(double x, double y, double z);

/* Forms the direction of u * (b - a) + v * (c - a) without float overflow. */
static vec3_t tangent_direction(const mesh_vertex_t *a, const mesh_vertex_t *b,
                                const mesh_vertex_t *c, double u, double v);

/* Adds one pair of UV derivative directions to each corner of a triangle. */
static void tangent_accumulate(tangent_sum_t *sums, const mesh_vertex_t *vertices,
                               const uint32_t *indices);

/* Projects the summed tangent into the vertex plane and recovers the UV orientation. */
static mesh_tangent_t tangent_frame(const mesh_vertex_t *vertex, tangent_sum_t sum);

mesh_status_t mesh_cpu_tangents(const mesh_cpu_t *cpu, mesh_tangent_t *out, size_t capacity)
{
    if (out == NULL)
        return MESH_ERR_ARG;
    mesh_status_t status = tangent_validate(cpu, capacity);
    if (status != MESH_OK)
        return status;
    tangent_sum_t *sums = calloc(cpu->vertex_count, sizeof(*sums));
    if (sums == NULL)
        return MESH_ERR_ALLOC;
    for (size_t i = 0; i < cpu->index_count; i += TANGENT_CORNERS)
        tangent_accumulate(sums, cpu->vertices, cpu->indices + i);
    for (size_t i = 0; i < cpu->vertex_count; i++)
        out[i] = tangent_frame(cpu->vertices + i, sums[i]);
    free(sums);
    return MESH_OK;
}

static mesh_status_t tangent_validate(const mesh_cpu_t *cpu, size_t capacity)
{
    if (cpu == NULL || cpu->vertices == NULL || cpu->indices == NULL ||
        cpu->vertex_count == 0 || cpu->index_count == 0)
        return MESH_ERR_ARG;
    if (capacity < cpu->vertex_count || cpu->vertex_count > SIZE_MAX / sizeof(tangent_sum_t) ||
        cpu->vertex_count > SIZE_MAX / sizeof(*cpu->vertices) ||
        cpu->index_count > SIZE_MAX / sizeof(*cpu->indices))
        return MESH_ERR_LIMIT;
    if (cpu->index_count % TANGENT_CORNERS != 0)
        return MESH_ERR_ARG;
    for (size_t i = 0; i < cpu->vertex_count; i++) {
        const mesh_vertex_t *v = cpu->vertices + i;
        if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz) ||
            !isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz) ||
            !isfinite(v->u) || !isfinite(v->v) ||
            (v->nx == 0 && v->ny == 0 && v->nz == 0))
            return MESH_ERR_ARG;
    }
    for (size_t i = 0; i < cpu->index_count; i++) {
        if (cpu->indices[i] >= cpu->vertex_count)
            return MESH_ERR_ARG;
    }
    return MESH_OK;
}

static vec3_t tangent_unit(double x, double y, double z)
{
    double length = sqrt(x * x + y * y + z * z);
    if (length == 0)
        return vec_zero();
    return vec_make((float)(x / length), (float)(y / length), (float)(z / length));
}

static vec3_t tangent_direction(const mesh_vertex_t *a, const mesh_vertex_t *b,
                                const mesh_vertex_t *c, double u, double v)
{
    return tangent_unit(u * ((double)b->px - a->px) + v * ((double)c->px - a->px),
                        u * ((double)b->py - a->py) + v * ((double)c->py - a->py),
                        u * ((double)b->pz - a->pz) + v * ((double)c->pz - a->pz));
}

static void tangent_accumulate(tangent_sum_t *sums, const mesh_vertex_t *vertices,
                               const uint32_t *indices)
{
    const mesh_vertex_t *a = vertices + indices[0];
    const mesh_vertex_t *b = vertices + indices[1];
    const mesh_vertex_t *c = vertices + indices[TANGENT_LAST];
    double du1 = (double)b->u - a->u, dv1 = (double)b->v - a->v;
    double du2 = (double)c->u - a->u, dv2 = (double)c->v - a->v;
    double determinant = du1 * dv2 - du2 * dv1;
    if (determinant == 0)
        return;

    /* Each face contributes unit directions. The magnitude of the reciprocal
     * determinant cancels on normalization, even for very small UV islands. */
    double sign = determinant < 0 ? -1.0 : 1.0;
    vec3_t t = tangent_direction(a, b, c, sign * dv2, -sign * dv1);
    vec3_t bdir = tangent_direction(a, b, c, -sign * du2, sign * du1);
    for (size_t i = 0; i < TANGENT_CORNERS; i++) {
        tangent_sum_t *sum = sums + indices[i];
        sum->tangent = vec_add(sum->tangent, t);
        sum->bitangent = vec_add(sum->bitangent, bdir);
    }
}

static mesh_tangent_t tangent_frame(const mesh_vertex_t *vertex, tangent_sum_t sum)
{
    vec3_t n = tangent_unit(vertex->nx, vertex->ny, vertex->nz);
    vec3_t t = vec_normalize(vec_cross(vec_cross(n, sum.tangent), n));
    if (vec_dot(t, t) == 0) {
        vec3_t axis = fabsf(n.y) < TANGENT_AXIS_LIMIT ? vec_up() : vec_make(0, 0, 1);
        t = vec_normalize(vec_cross(axis, n));
    }
    float sign = vec_dot(vec_cross(n, t), sum.bitangent) < 0 ? -1.0f : 1.0f;
    return (mesh_tangent_t){ .x = t.x, .y = t.y, .z = t.z, .w = sign };
}
