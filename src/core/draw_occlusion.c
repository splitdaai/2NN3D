/* A front-facing triangle and conservative clip planes, with no history or readback. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "draw_occlusion.h"

enum {
    DRAW_Y = 1, DRAW_Z = 2, DRAW_W = 3,
    DRAW_TRANSLATION = DRAW_W * MAT_ORDER
};
static const double DRAW_NDC_SPAN = 2;
static const double DRAW_DOT_GUARD = 16 * FLT_EPSILON;
static const double DRAW_DEPTH_GUARD = 64 * FLT_EPSILON;

typedef struct {
    double x, y, z;
} draw_point_t;

typedef struct {
    double x, y, z, w;
} draw_plane_t;

/* Require a current opaque mesh. LOD changes or skinning could replace its face. */
static const draw_entry_t *draw_owner(const draw_queue_t *queue, const scene_t *scene,
                                       const draw_occluder_t *face);

/* Reject any clipped vertex and projections dominated by cancellation. */
static bool draw_project(draw_point_t *out, mat4_t mvp, vec3_t vertex);

/* Positive on the interior of a CCW edge. Inset by a pixel to cover raster rounding. */
static draw_plane_t draw_edge(draw_point_t a, draw_point_t b, double margin);

/* Lower bound a homogeneous half-space over the whole transformed local bounding cube. */
static bool draw_inside(mat4_t mvp, float radius, draw_plane_t plane);

/* Require strict separation in depth and strict containment on every edge. */
static bool draw_hidden(mat4_t mvp, float radius, const draw_plane_t *edges, double depth);

draw_status_t draw_capture_occluder(draw_occluder_t *out, mesh_t mesh, const mesh_cpu_t *cpu,
                                    size_t triangle)
{
    if (!out || !mesh_is_live(mesh) || mesh.index_count <= 0 ||
        mesh.index_count % MESH_TRIANGLE_CORNERS != 0 || !cpu || !cpu->vertices || !cpu->indices ||
        cpu->vertex_count > SIZE_MAX / sizeof(*cpu->vertices) ||
        cpu->index_count > SIZE_MAX / sizeof(*cpu->indices) ||
        cpu->index_count > (size_t)mesh.index_count ||
        cpu->index_count % MESH_TRIANGLE_CORNERS != 0 ||
        triangle >= cpu->index_count / MESH_TRIANGLE_CORNERS)
        return DRAW_ERR_ARG;
    draw_occluder_t face = {.node = NN_REF_NONE, .vao = mesh.vao};
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; ++i) {
        uint32_t index = cpu->indices[triangle * MESH_TRIANGLE_CORNERS + i];
        if (index >= cpu->vertex_count)
            return DRAW_ERR_ARG;
        const mesh_vertex_t *v = &cpu->vertices[index];
        if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz))
            return DRAW_ERR_ARG;
        face.triangle[i] = vec_make(v->px, v->py, v->pz);
    }
    *out = face;
    return DRAW_OK;
}

void draw_occlude(draw_queue_t *queue, const scene_t *scene, const draw_view_t *view, mat4_t clip)
{
    assert(queue && scene && view && view->occluder);
    const draw_occluder_t *face = view->occluder;
    const draw_entry_t *owner = draw_owner(queue, scene, face);
    if (!owner || view->width_px <= 0 || view->height_px <= 0)
        return;
    mat4_t mvp = mat_mul(clip, owner->model);
    draw_point_t points[MESH_TRIANGLE_CORNERS];
    double depth = -1;
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; ++i) {
        if (!draw_project(&points[i], mvp, face->triangle[i]))
            return;
        depth = fmax(depth, points[i].z);
    }
    double margin = DRAW_NDC_SPAN / fmin(view->width_px, view->height_px) + DRAW_DEPTH_GUARD;
    draw_plane_t edges[MESH_TRIANGLE_CORNERS];
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; ++i)
        edges[i] = draw_edge(points[i], points[(i + 1) % MESH_TRIANGLE_CORNERS], margin);
    for (size_t i = 0; i < queue->count; ++i) {
        draw_entry_t *entry = &queue->entries[i];
        if (entry == owner || !entry->visible || queue->skin_by_slot[entry->node])
            continue;
        if (draw_hidden(mat_mul(clip, entry->model), entry->radius_m, edges, depth))
            entry->visible = false;
    }
}

static const draw_entry_t *draw_owner(const draw_queue_t *queue, const scene_t *scene,
                                       const draw_occluder_t *face)
{
    assert(face && scene && queue);
    size_t slot = NN_NONE;
    if (scene_resolve_ref(scene, &slot, face->node) != SCENE_OK || queue->skin_by_slot[slot])
        return NULL;
    const scene_node_t *node = &scene->nodes[slot];
    if (node->material.blend != SCENE_OPAQUE || node->detail || node->mesh.vao != face->vao)
        return NULL;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (entry->node == slot && entry->visible)
            return entry;
    }
    return NULL;
}

static bool draw_project(draw_point_t *out, mat4_t mvp, vec3_t vertex)
{
    assert(out);
    double clip[MAT_ORDER];
    double error = 0;
    for (size_t i = 0; i < MAT_ORDER; ++i) {
        double x = (double)mvp.m[i] * vertex.x;
        double y = (double)mvp.m[i + DRAW_Y * MAT_ORDER] * vertex.y;
        double z = (double)mvp.m[i + DRAW_Z * MAT_ORDER] * vertex.z;
        double w = mvp.m[i + DRAW_TRANSLATION];
        clip[i] = x + y + z + w;
        double bound = fabs(x) + fabs(y) + fabs(z) + fabs(w);
        if (!isfinite(bound) || bound >= FLT_MAX)
            return false;
        error = fmax(error, bound * DRAW_DOT_GUARD);
    }
    double w = clip[DRAW_W];
    if (w <= FLT_MIN || error * DRAW_NDC_SPAN > w * DRAW_DEPTH_GUARD)
        return false;
    double limit = w - DRAW_DEPTH_GUARD * w;
    for (size_t i = 0; i < DRAW_W; ++i) {
        if (fabs(clip[i]) >= limit)
            return false;
    }
    *out = (draw_point_t){clip[0] / w, clip[DRAW_Y] / w, clip[DRAW_Z] / w};
    return true;
}

static draw_plane_t draw_edge(draw_point_t a, draw_point_t b, double margin)
{
    double dx = b.x - a.x;
    double dy = b.y - a.y;
    double inset = margin * (fabs(dx) + fabs(dy));
    return (draw_plane_t){-dy, dx, 0, dy * a.x - dx * a.y - inset};
}

static bool draw_inside(mat4_t mvp, float radius, draw_plane_t plane)
{
    double lower = 0;
    for (size_t col = 0; col < MAT_ORDER; ++col) {
        const float *v = mvp.m + col * MAT_ORDER;
        double x = v[0] * plane.x;
        double y = v[DRAW_Y] * plane.y;
        double z = v[DRAW_Z] * plane.z;
        double w = v[DRAW_W] * plane.w;
        double dot = x + y + z + w;
        double error = (fabs(x) + fabs(y) + fabs(z) + fabs(w)) * DRAW_DOT_GUARD;
        lower += col == DRAW_W ? dot - error : -(fabs(dot) + error) * radius;
    }
    return isfinite(lower) && lower > 0;
}

static bool draw_hidden(mat4_t mvp, float radius, const draw_plane_t *edges, double depth)
{
    assert(edges);
    if (!(radius > 0) || !isfinite(radius))
        return false;
    /* A valid double-precision plane test cannot rescue a GPU dot product
     * outside float range. Bound each row before projecting the whole cube. */
    for (size_t row = 0; row < MAT_ORDER; ++row) {
        double bound = fabs(mvp.m[row + DRAW_TRANSLATION]);
        for (size_t col = 0; col < DRAW_W; ++col)
            bound += fabs(mvp.m[row + col * MAT_ORDER]) * radius;
        if (!isfinite(bound) || bound >= FLT_MAX)
            return false;
    }
    /* z > depth*w beyond the farthest corner, z < w before the far plane.
     * Together these require positive w and exclude near-plane intersections. */
    if (!draw_inside(mvp, radius, (draw_plane_t){0, 0, 1, -depth - DRAW_DEPTH_GUARD}) ||
        !draw_inside(mvp, radius, (draw_plane_t){0, 0, -1, 1}))
        return false;
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; ++i) {
        if (!draw_inside(mvp, radius, edges[i]))
            return false;
    }
    return true;
}
