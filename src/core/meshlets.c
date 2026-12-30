/* meshlets.c: partition rigid triangles in source order and clip whole runs per view. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../meshlets.h"

enum {
    MESHLET_AXES = 3,
    MESHLET_SIDES = 2,
    MESHLET_PLANES = MESHLET_AXES * MESHLET_SIDES,
    MESHLET_W = MAT_ORDER - 1,
    MESHLET_ROUNDING_ULPS = 16
};

typedef struct {
    float low[MESHLET_AXES];
    float high[MESHLET_AXES];
} meshlet_box_t;

/* One box per consecutive MESHLET_INDICES indices. Only the last box may be short. */
struct meshlet_set {
    size_t max_draws;
    uint32_t index_count;
    float extent;
    meshlet_box_t boxes[];
};

typedef struct {
    double normal[MESHLET_AXES];
    double offset;
} meshlet_plane_t;

/* Check required arrays and size limits before touching any elements. */
static mesh_status_t meshlet_validate(const mesh_cpu_t *cpu);

/* Fill one borrowed box for each complete or partial meshlet. Reject malformed geometry. */
static mesh_status_t meshlet_partition(meshlet_set_t *set, const mesh_cpu_t *cpu);

/* Extend the borrowed local box by one required vertex. */
static void meshlet_extend(meshlet_box_t *box, const mesh_vertex_t *vertex, bool first);

/* Derive the six local clip planes from the vertex shader matrix. Fail open on overflow. */
static bool meshlet_planes(meshlet_plane_t *planes, mat4_t clip, float extent);

/* True if the required box touches or crosses every required inward half-space. */
static bool meshlet_is_visible(const meshlet_box_t *box, const meshlet_plane_t *planes);

/* A single draw can skip only hidden ends, so stop at the first visible box on each side. */
static void meshlet_trim(meshlet_runs_t *runs, const meshlet_box_t *boxes, uint32_t count,
                         const meshlet_plane_t *planes);

/* Add a visible interval, bridging the smallest hidden gap only when the budget is full. */
static void meshlet_append(meshlet_runs_t *runs, uint32_t first, uint32_t end);

/* Retire one gap from a full borrowed list. Include the new trailing gap as a candidate. */
static void meshlet_bridge(meshlet_runs_t *runs, uint32_t first);

mesh_status_t meshlet_create(meshlet_set_t **out, const mesh_cpu_t *cpu, size_t max_draws)
{
    if (!out || !max_draws || max_draws > MESHLET_MAX_DRAWS)
        return MESH_ERR_ARG;
    mesh_status_t status = meshlet_validate(cpu);
    if (status != MESH_OK)
        return status;
    size_t count = 1 + (cpu->index_count - 1) / MESHLET_INDICES;
    if (count > (PTRDIFF_MAX - sizeof(meshlet_set_t)) / sizeof(meshlet_box_t))
        return MESH_ERR_LIMIT;
    meshlet_set_t *set = malloc(sizeof(*set) + count * sizeof(meshlet_box_t));
    if (!set)
        return MESH_ERR_ALLOC;

    set->max_draws = max_draws;
    set->index_count = (uint32_t)cpu->index_count;
    set->extent = 0;
    status = meshlet_partition(set, cpu);
    if (status != MESH_OK) {
        meshlet_destroy(set);
        return status;
    }
    *out = set;
    return MESH_OK;
}

void meshlet_destroy(meshlet_set_t *set)
{
    free(set);
}

meshlet_runs_t meshlet_select(mesh_t mesh, mat4_t clip)
{
    const meshlet_set_t *set = mesh.meshlets;
    assert(set && set->index_count);
    meshlet_runs_t runs = {.limit = set->max_draws};
    if (mesh.index_count <= 0 || (uint32_t)mesh.index_count > set->index_count)
        return runs;
    uint32_t count = (uint32_t)mesh.index_count;
    meshlet_plane_t planes[MESHLET_PLANES] = {0};
    if (!meshlet_planes(planes, clip, set->extent)) {
        meshlet_append(&runs, 0, count);
        return runs;
    }
    if (set->max_draws == 1) {
        meshlet_trim(&runs, set->boxes, count, planes);
        return runs;
    }
    for (uint32_t first = 0; first < count; first += MESHLET_INDICES) {
        if (!meshlet_is_visible(&set->boxes[first / MESHLET_INDICES], planes))
            continue;
        uint32_t end = first + MESHLET_INDICES;
        meshlet_append(&runs, first, end < count ? end : count);
    }
    return runs;
}

static mesh_status_t meshlet_validate(const mesh_cpu_t *cpu)
{
    if (!cpu || !cpu->vertices || !cpu->indices || !cpu->vertex_count || !cpu->index_count)
        return MESH_ERR_ARG;
    if (cpu->index_count > INT32_MAX || cpu->index_count > PTRDIFF_MAX / sizeof(*cpu->indices) ||
        cpu->vertex_count > PTRDIFF_MAX / sizeof(*cpu->vertices))
        return MESH_ERR_LIMIT;
    if (cpu->index_count % MESH_TRIANGLE_CORNERS)
        return MESH_ERR_ARG;
    return MESH_OK;
}

static mesh_status_t meshlet_partition(meshlet_set_t *set, const mesh_cpu_t *cpu)
{
    assert(set && cpu && cpu->indices && cpu->vertices);
    assert(set->index_count == cpu->index_count);
    for (size_t i = 0; i < set->index_count; i++) {
        uint32_t index = cpu->indices[i];
        if (index >= cpu->vertex_count)
            return MESH_ERR_ARG;
        const mesh_vertex_t *vertex = &cpu->vertices[index];
        if (!isfinite(vertex->px) || !isfinite(vertex->py) || !isfinite(vertex->pz))
            return MESH_ERR_ARG;
        meshlet_extend(&set->boxes[i / MESHLET_INDICES], vertex, i % MESHLET_INDICES == 0);
    }
    set->extent = mesh_radius(cpu);
    return isfinite(set->extent) ? MESH_OK : MESH_ERR_ARG;
}

static void meshlet_extend(meshlet_box_t *box, const mesh_vertex_t *vertex, bool first)
{
    assert(box && vertex);
    const float point[] = {vertex->px, vertex->py, vertex->pz};
    for (size_t axis = 0; axis < MESHLET_AXES; axis++) {
        float value = point[axis];
        if (first || value < box->low[axis])
            box->low[axis] = value;
        if (first || value > box->high[axis])
            box->high[axis] = value;
        assert(box->high[axis] >= box->low[axis]);
    }
}

static bool meshlet_planes(meshlet_plane_t *planes, mat4_t clip, float extent)
{
    assert(planes && extent >= 0);
    /* Bound rounding of both float dot products even when their terms cancel. */
    double magnitude = 1;
    double bound = fmax(extent, 1);
    for (size_t i = 0; i < MAT_FLOATS; i++) {
        double value = fabs(clip.m[i]);
        magnitude += i / MAT_ORDER == MESHLET_W ? value : value * bound;
    }
    if (!(magnitude < FLT_MAX))
        return false;
    double padding = magnitude * (double)MESHLET_ROUNDING_ULPS * FLT_EPSILON;
    for (size_t i = 0; i < MESHLET_PLANES; i++) {
        const float *axis = clip.m + i / MESHLET_SIDES;
        const float *w = clip.m + MESHLET_W;
        double sign = i % MESHLET_SIDES ? -1 : 1;
        for (size_t j = 0; j < MESHLET_AXES; j++) {
            size_t col = j * MAT_ORDER;
            planes[i].normal[j] = w[col] + sign * axis[col];
        }
        size_t last = MESHLET_W * MAT_ORDER;
        planes[i].offset = w[last] + sign * axis[last] + padding;
    }
    return true;
}

static bool meshlet_is_visible(const meshlet_box_t *box, const meshlet_plane_t *planes)
{
    assert(box && planes);
    for (size_t i = 0; i < MESHLET_PLANES; i++) {
        double maximum = planes[i].offset;
        for (size_t j = 0; j < MESHLET_AXES; j++) {
            double scale = planes[i].normal[j];
            maximum += scale * (scale < 0 ? box->low[j] : box->high[j]);
        }
        if (maximum < 0)
            return false;
    }
    return true;
}

static void meshlet_trim(meshlet_runs_t *runs, const meshlet_box_t *boxes, uint32_t count,
                         const meshlet_plane_t *planes)
{
    assert(runs && boxes && planes);
    assert(runs->limit == 1 && !runs->count && count);
    uint32_t first = 0;
    while (first < count && !meshlet_is_visible(&boxes[first / MESHLET_INDICES], planes))
        first += MESHLET_INDICES;
    if (first >= count)
        return;
    uint32_t end = count;
    while (end > first + MESHLET_INDICES) {
        uint32_t last = (end - 1) / MESHLET_INDICES;
        if (meshlet_is_visible(&boxes[last], planes))
            break;
        end = last * MESHLET_INDICES;
    }
    meshlet_append(runs, first, end);
}

static void meshlet_append(meshlet_runs_t *runs, uint32_t first, uint32_t end)
{
    assert(runs && first < end);
    assert(runs->limit && runs->count <= runs->limit && runs->limit <= MESHLET_MAX_DRAWS);
    bool adjacent = runs->count && runs->ranges[runs->count - 1].end == first;
    if (!adjacent && runs->count == runs->limit)
        meshlet_bridge(runs, first);
    if (adjacent || runs->count == runs->limit) {
        runs->ranges[runs->count - 1].end = end;
        return;
    }
    runs->ranges[runs->count++] = (meshlet_range_t){.first = first, .end = end};
}

static void meshlet_bridge(meshlet_runs_t *runs, uint32_t first)
{
    assert(runs && runs->count == runs->limit);
    meshlet_range_t *ranges = runs->ranges;
    size_t last = runs->count - 1;
    assert(first > ranges[last].end);
    size_t best = last;
    uint32_t smallest = first - ranges[last].end;
    for (size_t i = 0; i < last; i++) {
        uint32_t gap = ranges[i + 1].first - ranges[i].end;
        if (gap < smallest) {
            smallest = gap;
            best = i;
        }
    }
    if (best == last)
        return;
    ranges[best].end = ranges[best + 1].end;
    size_t remaining = last - best - 1;
    if (remaining)
        memmove(&ranges[best + 1], &ranges[best + 2], remaining * sizeof(*ranges));
    runs->count--;
}
