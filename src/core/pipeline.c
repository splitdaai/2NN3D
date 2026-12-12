#include "nn3d/pipeline.h"
#include <math.h>
#include <stdlib.h>

float pipe_linear(float s)
{
    if (s <= 0 || s >= 1)
        return vec_clampf(s, 0, 1);
    return s <= .04045f ? s / 12.92f : powf((s + .055f) / 1.055f, 2.4f);
}
float pipe_srgb(float s)
{
    if (s <= 0 || s >= 1)
        return vec_clampf(s, 0, 1);
    return s <= .0031308f ? 12.92f * s : 1.055f * powf(s, 1 / 2.4f) - .055f;
}
float pipe_pixels(float radius, float depth, float focal_px)
{
    return depth <= radius ? INFINITY
                           : radius * focal_px / sqrtf((depth - radius) * (depth + radius));
}
unsigned pipe_lod(pipe_item_t *i, float px)
{
    unsigned levels = i->count > PIPE_LEVELS ? PIPE_LEVELS : i->count;
    if (i->level >= levels)
        i->level = 0;
    while (i->level + 1 < levels && px < i->threshold[i->level] * .95f)
        i->level++;
    while (i->level && px > i->threshold[i->level - 1] * 1.05f)
        i->level--;
    return i->level;
}
static bool before(pipe_key_t a, pipe_key_t b)
{
    if (a.blend != b.blend)
        return !a.blend;
    if (a.blend)
        return a.depth > b.depth;
    if (a.texture != b.texture)
        return a.texture < b.texture;
    if (a.mesh != b.mesh)
        return a.mesh < b.mesh;
    return a.depth < b.depth;
}
void pipe_sort(pipe_key_t *k, size_t n)
{
    for (size_t i = 1; i < n; i++) {
        pipe_key_t v = k[i];
        size_t j = i;
        while (j && before(v, k[j - 1])) {
            k[j] = k[j - 1];
            j--;
        }
        k[j] = v;
    }
}
bool pipe_visible(mat4_t vp, vec3_t eye, vec3_t center, float radius, float limit)
{
    if (limit > 0 && vec_length(vec_sub(center, eye)) > limit + radius)
        return false;
    return mat_is_sphere_visible(mat_mul(vp, mat_translate(center)), radius);
}
static float random_unit(uint32_t *s)
{
    *s = 1664525u * (*s) + 1013904223u;
    return (float)(*s >> 8) * (1.0f / 16777216.0f);
}
bool pipe_scatter(const terrain_t *t, pipe_scatter_t c, pipe_instance_t *o, size_t capacity,
                  pipe_cell_t *groups, size_t nc, size_t *used, size_t *ng)
{
    if (!t || !o || !groups || !ng || !used || !c.side || !c.cell_side || c.side > 4096 ||
        c.side % c.cell_side || !(c.width > 0) || c.min_gap < 0 ||
        (c.exclusion_count && !c.exclusions))
        return false;
    unsigned grid = c.side / c.cell_side;
    if ((size_t)c.side * c.side > capacity || (size_t)grid * grid > nc)
        return false;
    float spacing = c.width / (float)c.side, jitter = spacing - c.min_gap;
    if (jitter < 0)
        return false;
    uint32_t seed = c.seed;
    *used = *ng = 0;
    for (unsigned z = 0; z < grid; z++)
        for (unsigned x = 0; x < grid; x++) {
            size_t start = *used;
            float extent = spacing * (float)c.cell_side;
            vec3_t center = vec_make(((float)x + .5f) * extent - c.width * .5f, 0,
                                     ((float)z + .5f) * extent - c.width * .5f);
            float radius = 0;
            for (unsigned j = 0; j < c.cell_side; j++)
                for (unsigned i = 0; i < c.cell_side; i++) {
                    vec3_t p = center, n;
                    p.x += ((float)i + .5f) * spacing - .5f * extent +
                           (random_unit(&seed) - .5f) * jitter;
                    p.z += ((float)j + .5f) * spacing - .5f * extent +
                           (random_unit(&seed) - .5f) * jitter;
                    if (terrain_height(t, &p.y, p.x, p.z) || terrain_normal(t, &n, p.x, p.z))
                        return false;
                    if (p.y < c.min_height || p.y > c.max_height || n.y < c.min_up ||
                        n.y > c.max_up)
                        continue;
                    bool skip = false;
                    for (size_t a = 0; a < c.exclusion_count; a++) {
                        vec3_t d = vec_sub(p, c.exclusions[a]);
                        d.y = 0;
                        if (vec_length(d) < c.exclusion_radius) {
                            skip = true;
                            break;
                        }
                    }
                    if (skip)
                        continue;
                    float yaw = 6.2831853f * random_unit(&seed),
                          scale = .65f + .35f * random_unit(&seed);
                    o[(*used)++] = (pipe_instance_t){
                        p, yaw, scale, {.62f, .65f + .35f * random_unit(&seed), .32f}};
                    radius = fmaxf(radius, vec_length(vec_sub(p, center)));
                }
            if (*used > start)
                groups[(*ng)++] = (pipe_cell_t){center, radius, start, *used - start};
        }
    return true;
}
static vec3_t point(mesh_vertex_t v) { return vec_make(v.px, v.py, v.pz); }
bool pipe_tangents(const mesh_cpu_t *m, pipe_extra_t *e)
{
    if (!m || !m->vertices || !m->indices || !e || m->index_count % 3 ||
        m->vertex_count > SIZE_MAX / (2 * sizeof(vec3_t)))
        return false;
    vec3_t *a = calloc(m->vertex_count * 2, sizeof(vec3_t));
    if (!a)
        return false;
    vec3_t *b = a + m->vertex_count;
    for (size_t k = 0; k < m->index_count; k += 3) {
        uint32_t *id = m->indices + k;
        if (id[0] >= m->vertex_count || id[1] >= m->vertex_count || id[2] >= m->vertex_count) {
            free(a);
            return false;
        }
        mesh_vertex_t p = m->vertices[id[0]], q = m->vertices[id[1]], r = m->vertices[id[2]];
        vec3_t x = vec_sub(point(q), point(p)), y = vec_sub(point(r), point(p));
        float u = q.u - p.u, v = q.v - p.v, s = r.u - p.u, t = r.v - p.v, d = u * t - v * s;
        if (fabsf(d) < 1e-10f)
            continue;
        vec3_t ta = vec_scale(vec_sub(vec_scale(x, t), vec_scale(y, v)), 1 / d);
        vec3_t tb = vec_scale(vec_sub(vec_scale(y, u), vec_scale(x, s)), 1 / d);
        for (int j = 0; j < 3; j++) {
            a[id[j]] = vec_add(a[id[j]], ta);
            b[id[j]] = vec_add(b[id[j]], tb);
        }
    }
    for (size_t i = 0; i < m->vertex_count; i++) {
        mesh_vertex_t v = m->vertices[i];
        vec3_t n = vec_normalize(vec_make(v.nx, v.ny, v.nz));
        vec3_t t = vec_normalize(vec_sub(a[i], vec_scale(n, vec_dot(n, a[i]))));
        if (vec_length(t) < .5f)
            t = vec_normalize(vec_cross(fabsf(n.y) < .9f ? vec_up() : vec_make(0, 0, 1), n));
        e[i].tangent =
            (pipe_vec4_t){t.x, t.y, t.z, vec_dot(vec_cross(n, t), b[i]) < 0 ? -1.f : 1.f};
    }
    free(a);
    return true;
}
