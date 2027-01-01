/* depth.c: conservative current-view coverage from a bounded set of opaque mesh faces. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "nn3d/depth.h"

enum {
    DEPTH_Y = 1, DEPTH_Z = 2, DEPTH_W = 3, DEPTH_TRANSLATION = DEPTH_W * MAT_ORDER,
    DEPTH_QUAD = 4, DEPTH_BOX_CORNERS = 8, DEPTH_HALF = DEPTH_SIDE / 2,
    DEPTH_QUERY_SPAN = 4, DEPTH_PAIR = 2, DEPTH_THIRD = MESH_TRIANGLE_CORNERS - 1,
    DEPTH_BOX_X = 1, DEPTH_BOX_Y = 2, DEPTH_BOX_Z = 4
};

static const double DEPTH_NDC_SPAN = 2;
static const float DEPTH_RADIUS_GUARD = 1 + 8 * FLT_EPSILON;
static const double DEPTH_CROSS_ERROR = 8;
static const double DEPTH_DOT_ERROR = 16 * FLT_EPSILON;
static const double DEPTH_PROJECT_ERROR = 64 * FLT_EPSILON;
/* Allow four steps even on a 16-bit depth surface, plus projection rounding. */
static const double DEPTH_SEPARATION = 1.0 / 8192 + 2 * DEPTH_PROJECT_ERROR;

typedef struct {
    double x, y, z;
} depth_point_t;

typedef struct {
    double x, y, offset;
} depth_edge_t;

/* Bounds are inclusive. Coordinates are always relative to the current mip level. */
typedef struct {
    size_t left, bottom, right, top;
} depth_rect_t;

typedef struct {
    depth_edge_t edges[DEPTH_QUAD];
    size_t count;
    float farthest;
} depth_polygon_t;

/* Copy the selected corner into required storage from a range-checked index list. */
static bool depth_copy_point(vec3_t *out, const mesh_cpu_t *cpu, size_t index);

/* Return the visible opaque entry matching this source, or NULL for any stale input. */
static const draw_entry_t *depth_owner(const draw_queue_t *queue, const scene_t *scene,
                                       const depth_source_t *source);

/* Report whether a live source covered any new cells in the required leaf grid. */
static bool depth_rasterize(float *cells, const depth_source_t *source, mat4_t clip,
                            double margin);

/* Project one required point. Reject clipping, overflow or unreliable NDC coordinates. */
static bool depth_project(depth_point_t *out, const mat4_t *clip, vec3_t point);

/* Combine consecutive ABC, ACD faces only across the same watertight internal edge. */
static bool depth_is_quad(depth_point_t *points, const vec3_t *indices, const mat4_t *clip,
                          double margin);

/* True for a corner guaranteed to stay counter-clockwise after raster rounding. */
static bool depth_left_turn(depth_point_t a, depth_point_t b, depth_point_t c, double margin);

/* Interior half-space inset by the supplied axis-aligned radius in screen coordinates. */
static depth_edge_t depth_edge(depth_point_t a, depth_point_t b, double radius);

/* Test a sample centre against one inset edge. */
static bool depth_inside(depth_edge_t edge, double x, double y);

/* Return true upon writing any fully covered cells. All buffers are required. */
static bool depth_fill(float *cells, const depth_point_t *points, size_t count, double margin);

/* Test the whole cell, including the raster guard, against each edge of a required polygon. */
static bool depth_covered(const depth_polygon_t *polygon, size_t x, size_t y);

/* Include a projected point strictly inside the frustum in a required leaf rectangle. */
static void depth_expand(depth_rect_t *rect, depth_point_t point);

/* Reduce each group of four leaf or intermediate cells to its farthest possible depth. */
static void depth_reduce(float *cells);

/* Compute a conservative screen rectangle for the current draw's entire local bound. */
static bool depth_hidden(const float *cells, mat4_t clip, float radius);

/* Compare against a bounded number of cells in the appropriate mip of a required tree. */
static bool depth_test(const float *cells, depth_rect_t rect, double nearest);

draw_status_t depth_capture(depth_source_t *out, mesh_t mesh, const mesh_cpu_t *cpu)
{
    return depth_capture_parts(out, mesh, cpu, 1);
}

draw_status_t depth_capture_parts(depth_source_t *out, mesh_t mesh, const mesh_cpu_t *parts,
                                  size_t count)
{
    if (!out || !parts || !count || !mesh_is_live(mesh) || mesh.index_count <= 0 ||
        mesh.skin_vbo || count > (size_t)mesh.index_count / MESH_TRIANGLE_CORNERS)
        return DRAW_ERR_ARG;
    depth_source_t source = {.node = NN_REF_NONE, .mesh = mesh};
    size_t remaining = (size_t)mesh.index_count;
    for (size_t i = 0; i < count; ++i) {
        const mesh_cpu_t *cpu = &parts[i];
        if (!cpu->vertices || !cpu->indices || !cpu->index_count || cpu->index_count > remaining ||
            cpu->index_count % MESH_TRIANGLE_CORNERS ||
            cpu->vertex_count > SIZE_MAX / sizeof(*cpu->vertices))
            return DRAW_ERR_ARG;
        remaining -= cpu->index_count;
        size_t available = DEPTH_CORNERS - source.count;
        size_t take = cpu->index_count < available ? cpu->index_count : available;
        for (size_t j = 0; j < take; ++j) {
            if (!depth_copy_point(&source.points[source.count], cpu, j))
                return DRAW_ERR_ARG;
            ++source.count;
        }
    }
    if (remaining)
        return DRAW_ERR_ARG;
    *out = source;
    return DRAW_OK;
}

void depth_filter(depth_pyramid_t *pyramid, draw_queue_t *queue, const scene_t *scene,
                  depth_view_t view)
{
    if (!pyramid)
        return;
    pyramid->hidden = 0;
    if (!queue || !scene || queue->count > SCENE_MAX_NODES || scene->count > SCENE_MAX_NODES ||
        view.width_px <= 0 || view.height_px <= 0)
        return;
    double pixel = DEPTH_NDC_SPAN / fmin(view.width_px, view.height_px);
    double margin = pixel + (double)DEPTH_PAIR * DEPTH_PROJECT_ERROR;
    float *cells = pyramid->cells;
    for (size_t i = 0; i < DEPTH_SIDE * DEPTH_SIDE; ++i) {
        cells[i] = 1;
    }
    bool covered = false;
    for (size_t i = 0; i < DEPTH_SOURCES; ++i) {
        const depth_source_t *source = &pyramid->sources[i];
        const draw_entry_t *entry = depth_owner(queue, scene, source);
        if (entry)
            covered |= depth_rasterize(cells, source, mat_mul(view.clip, entry->model), margin);
    }
    if (!covered)
        return;
    depth_reduce(cells);
    for (size_t i = 0; i < queue->count; ++i) {
        draw_entry_t *entry = &queue->entries[i];
        if (!entry->visible || entry->node >= scene->count || queue->skin_by_slot[entry->node])
            continue;
        if (depth_hidden(cells, mat_mul(view.clip, entry->model), entry->radius_m)) {
            /* A recorded queue must never replay this view's hidden flags. */
            queue->recording = 0;
            entry->visible = false;
            ++pyramid->hidden;
        }
    }
}

static bool depth_copy_point(vec3_t *out, const mesh_cpu_t *cpu, size_t index)
{
    assert(out && cpu && index < cpu->index_count);
    uint32_t vertex = cpu->indices[index];
    if (vertex >= cpu->vertex_count)
        return false;
    const mesh_vertex_t *v = &cpu->vertices[vertex];
    if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz))
        return false;
    *out = vec_make(v->px, v->py, v->pz);
    return true;
}

static const draw_entry_t *depth_owner(const draw_queue_t *queue, const scene_t *scene,
                                       const depth_source_t *source)
{
    assert(queue && scene && source);
    size_t slot = NN_NONE;
    if (!source->count || source->count > DEPTH_CORNERS || source->count % MESH_TRIANGLE_CORNERS ||
        scene_resolve_ref(scene, &slot, source->node) != SCENE_OK || queue->skin_by_slot[slot])
        return NULL;
    const scene_node_t *node = &scene->nodes[slot];
    const mesh_t mesh = source->mesh;
    if (node->material.blend != SCENE_OPAQUE || node->detail || !mesh_is_live(mesh) ||
        mesh.index_count <= 0 || source->count > (size_t)mesh.index_count || mesh.skin_vbo)
        return NULL;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        const mesh_t draw = entry->mesh;
        if (entry->visible && entry->node == slot && draw.vao == mesh.vao &&
            draw.vbo == mesh.vbo && draw.ebo == mesh.ebo && draw.index_count == mesh.index_count)
            return entry;
    }
    return NULL;
}

static bool depth_rasterize(float *cells, const depth_source_t *source, mat4_t clip,
                            double margin)
{
    assert(cells && source);
    assert(source->count <= DEPTH_CORNERS);
    bool covered = false;
    for (size_t i = 0; i < source->count; i += MESH_TRIANGLE_CORNERS) {
        const vec3_t *face = source->points + i;
        depth_point_t points[DEPTH_QUAD] = {0};
        if (!depth_project(points, &clip, face[0]) || !depth_project(points + 1, &clip, face[1]) ||
            !depth_project(points + DEPTH_THIRD, &clip, face[DEPTH_THIRD]))
            continue;
        bool quad = source->count - i >= DEPTH_PAIR * MESH_TRIANGLE_CORNERS &&
                    depth_is_quad(points, face, &clip, margin);
        size_t count = quad ? DEPTH_QUAD : MESH_TRIANGLE_CORNERS;
        covered |= depth_fill(cells, points, count, margin);
        if (quad)
            i += MESH_TRIANGLE_CORNERS;
    }
    return covered;
}

static bool depth_project(depth_point_t *out, const mat4_t *clip, vec3_t point)
{
    assert(out && clip);
    double value[MAT_ORDER] = {0};
    double error = FLT_MIN;
    for (size_t row = 0; row < MAT_ORDER; ++row) {
        double x = (double)clip->m[row] * point.x;
        double y = (double)clip->m[row + MAT_ORDER] * point.y;
        double z = (double)clip->m[row + DEPTH_Z * MAT_ORDER] * point.z;
        double w = clip->m[row + DEPTH_TRANSLATION];
        double bound = fabs(x) + fabs(y) + fabs(z) + fabs(w);
        if (!isfinite(bound) || bound >= FLT_MAX)
            return false;
        value[row] = x + y + z + w;
        error = fmax(error, bound * DEPTH_DOT_ERROR);
    }
    double w = value[DEPTH_W];
    if (error * DEPTH_NDC_SPAN > w * DEPTH_PROJECT_ERROR)
        return false;
    double limit = w * (1 - DEPTH_PROJECT_ERROR);
    for (size_t i = 0; i < DEPTH_W; ++i) {
        if (fabs(value[i]) >= limit)
            return false;
    }
    *out = (depth_point_t){.x = value[0] / w, .y = value[DEPTH_Y] / w, .z = value[DEPTH_Z] / w};
    return true;
}

static bool depth_is_quad(depth_point_t *points, const vec3_t *indices, const mat4_t *clip,
                          double margin)
{
    assert(points && indices && clip);
    const vec3_t *next = indices + MESH_TRIANGLE_CORNERS;
    vec3_t first = indices[0];
    vec3_t third = indices[DEPTH_THIRD];
    if (first.x != next[0].x || first.y != next[0].y || first.z != next[0].z ||
        third.x != next[1].x || third.y != next[1].y || third.z != next[1].z)
        return false;
    if (!depth_project(points + MESH_TRIANGLE_CORNERS, clip, next[DEPTH_THIRD]))
        return false;
    for (size_t i = 0; i < DEPTH_QUAD; ++i) {
        depth_point_t b = points[(i + 1) % DEPTH_QUAD];
        depth_point_t c = points[(i + DEPTH_PAIR) % DEPTH_QUAD];
        if (!depth_left_turn(points[i], b, c, margin))
            return false;
    }
    return true;
}

static bool depth_left_turn(depth_point_t a, depth_point_t b, depth_point_t c, double margin)
{
    /* Each difference can move by twice the vertex guard in either direction.
     * Bound both products before discarding the shared interior edge. */
    double x = b.x - a.x;
    double y = b.y - a.y;
    double u = c.x - a.x;
    double v = c.y - a.y;
    double drift = DEPTH_NDC_SPAN * margin * (fabs(x) + fabs(y) + fabs(u) + fabs(v));
    return x * v - y * u > drift + DEPTH_CROSS_ERROR * margin * margin;
}

static depth_edge_t depth_edge(depth_point_t a, depth_point_t b, double radius)
{
    double x = a.y - b.y;
    double y = b.x - a.x;
    double inset = radius * (fabs(x) + fabs(y));
    return (depth_edge_t){.x = x, .y = y, .offset = -(x * a.x + y * a.y) - inset};
}

static bool depth_inside(depth_edge_t edge, double x, double y)
{
    return edge.x * x + edge.y * y + edge.offset > 0;
}

static bool depth_fill(float *cells, const depth_point_t *points, size_t count, double margin)
{
    assert(cells && points);
    assert(count == DEPTH_QUAD || count == MESH_TRIANGLE_CORNERS);
    depth_rect_t bounds = {.left = DEPTH_SIDE, .bottom = DEPTH_SIDE};
    depth_polygon_t polygon = {.count = count, .farthest = -1};
    double inset = margin + 1.0 / (double)DEPTH_SIDE;
    for (size_t i = 0; i < count; ++i) {
        depth_expand(&bounds, points[i]);
        polygon.farthest = fmaxf(polygon.farthest, (float)points[i].z);
        polygon.edges[i] = depth_edge(points[i], points[(i + 1) % count], inset);
    }
    bool covered = false;
    for (size_t y = bounds.bottom; y <= bounds.top; ++y) {
        for (size_t x = bounds.left; x <= bounds.right; ++x) {
            float *cell = cells + y * DEPTH_SIDE + x;
            if (*cell > polygon.farthest && depth_covered(&polygon, x, y)) {
                *cell = polygon.farthest;
                covered = true;
            }
        }
    }
    return covered;
}

static bool depth_covered(const depth_polygon_t *polygon, size_t x, size_t y)
{
    assert(polygon && polygon->count <= DEPTH_QUAD);
    assert(x < DEPTH_SIDE && y < DEPTH_SIDE);
    double centre_x = ((double)x * DEPTH_NDC_SPAN + 1) / (double)DEPTH_SIDE - 1;
    double centre_y = ((double)y * DEPTH_NDC_SPAN + 1) / (double)DEPTH_SIDE - 1;
    for (size_t i = 0; i < polygon->count; ++i) {
        if (!depth_inside(polygon->edges[i], centre_x, centre_y))
            return false;
    }
    return true;
}

static void depth_expand(depth_rect_t *rect, depth_point_t point)
{
    assert(rect && fabs(point.x) < 1 && fabs(point.y) < 1);
    size_t x = (size_t)((point.x + 1) * (double)DEPTH_HALF);
    size_t y = (size_t)((point.y + 1) * (double)DEPTH_HALF);
    assert(x < DEPTH_SIDE && y < DEPTH_SIDE);
    rect->left = x < rect->left ? x : rect->left;
    rect->right = x > rect->right ? x : rect->right;
    rect->bottom = y < rect->bottom ? y : rect->bottom;
    rect->top = y > rect->top ? y : rect->top;
}

static void depth_reduce(float *cells)
{
    assert(cells);
    assert((DEPTH_SIDE & (DEPTH_SIDE - 1)) == 0);
    for (size_t width = DEPTH_SIDE; width > 1; width >>= 1) {
        float *parent = cells + width * width;
        size_t count = width * width / DEPTH_QUAD;
        for (size_t i = 0; i < count; ++i) {
            size_t row = i / (width >> 1);
            const float *child = cells + row * width + DEPTH_PAIR * i;
            float bottom = fmaxf(child[0], child[1]);
            float top = fmaxf(child[width], child[width + 1]);
            parent[i] = fmaxf(bottom, top);
        }
        cells = parent;
    }
}

static bool depth_hidden(const float *cells, mat4_t clip, float radius)
{
    assert(cells);
    if (!(radius >= sqrtf(FLT_MIN)) || !isfinite(radius))
        return false;
    /* Include the last bit lost while accumulating a float radius. */
    radius *= DEPTH_RADIUS_GUARD;
    depth_rect_t rect = {.left = DEPTH_SIDE, .bottom = DEPTH_SIDE};
    double nearest = 1;
    /* Perspective projection extrema over a positive-w box occur at corners. */
    for (size_t i = 0; i < DEPTH_BOX_CORNERS; ++i) {
        vec3_t point = vec_make(i & DEPTH_BOX_X ? radius : -radius,
                                i & DEPTH_BOX_Y ? radius : -radius,
                                i & DEPTH_BOX_Z ? radius : -radius);
        depth_point_t screen = {0};
        if (!depth_project(&screen, &clip, point))
            return false;
        depth_expand(&rect, screen);
        nearest = fmin(nearest, screen.z);
    }
    return depth_test(cells, rect, nearest - DEPTH_SEPARATION);
}

static bool depth_test(const float *cells, depth_rect_t rect, double nearest)
{
    assert(cells && rect.left <= rect.right && rect.bottom <= rect.top);
    size_t width = DEPTH_SIDE;
    while (rect.right - rect.left >= DEPTH_QUERY_SPAN ||
           rect.top - rect.bottom >= DEPTH_QUERY_SPAN) {
        cells += width * width;
        width >>= 1;
        rect.left >>= 1;
        rect.right >>= 1;
        rect.bottom >>= 1;
        rect.top >>= 1;
    }
    assert(width && rect.right < width && rect.top < width);
    for (size_t y = rect.bottom; y <= rect.top; ++y) {
        for (size_t x = rect.left; x <= rect.right; ++x) {
            if (cells[y * width + x] >= nearest)
                return false;
        }
    }
    return true;
}
