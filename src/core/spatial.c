/* Fixed-storage bounding volume hierarchy. Heap index zero is unused. */
#include <assert.h>
#include <math.h>

#include "nn3d/spatial.h"

enum { SPATIAL_CHILDREN = 2 };
static const spatial_box_t SPATIAL_EMPTY = {
    .low = {INFINITY, INFINITY, INFINITY},
    .high = {-INFINITY, -INFINITY, -INFINITY}
};

/* Reject unordered or unbounded ranges at the public boundary. */
static bool spatial_valid(spatial_box_t box);

/* Empty branches reject any finite query. Touching boxes are candidates. */
static bool spatial_overlaps(spatial_box_t a, spatial_box_t b);

/* Union two subtrees, ignoring empty children. */
static spatial_box_t spatial_merge(spatial_box_t a, spatial_box_t b);

/* Translate slot order across the wrap from the deepest to the shallower leaves. */
static size_t spatial_leaf(const spatial_t *index, size_t slot);

spatial_status_t spatial_init(spatial_t *index, spatial_box_t *storage, size_t capacity,
                              size_t count)
{
    if (!index || !storage || !count || count > capacity / SPATIAL_BOXES_PER_SLOT ||
        count > SIZE_MAX / sizeof(*storage) / SPATIAL_BOXES_PER_SLOT)
        return SPATIAL_ERR_ARG;
    size_t first = 1;
    while (first < count)
        first *= SPATIAL_CHILDREN;
    for (size_t i = 1; i < count * SPATIAL_BOXES_PER_SLOT; ++i)
        storage[i] = SPATIAL_EMPTY;
    *index = (spatial_t){.nodes = storage, .count = count, .first_leaf = first};
    return SPATIAL_OK;
}

spatial_status_t spatial_bounds(spatial_box_t *out, vec3_t from, vec3_t to, vec3_t half)
{
    if (!out || !spatial_valid((spatial_box_t){from, from}) ||
        !spatial_valid((spatial_box_t){to, to}) ||
        !spatial_valid((spatial_box_t){vec_zero(), half}))
        return SPATIAL_ERR_ARG;
    spatial_box_t box = spatial_merge((spatial_box_t){from, from}, (spatial_box_t){to, to});
    vec3_t a = vec_sub(box.low, half);
    vec3_t b = vec_add(box.high, half);
    box.low = vec_make(nextafterf(a.x, -INFINITY), nextafterf(a.y, -INFINITY),
                       nextafterf(a.z, -INFINITY));
    box.high = vec_make(nextafterf(b.x, INFINITY), nextafterf(b.y, INFINITY),
                        nextafterf(b.z, INFINITY));
    if (!spatial_valid(box))
        return SPATIAL_ERR_ARG;
    *out = box;
    return SPATIAL_OK;
}

spatial_status_t spatial_set(spatial_t *index, size_t slot, const spatial_box_t *box)
{
    if (!index || !index->nodes || slot >= index->count || (box && !spatial_valid(*box)))
        return SPATIAL_ERR_ARG;
    spatial_box_t *nodes = index->nodes;
    size_t i = spatial_leaf(index, slot);
    nodes[i] = box ? *box : SPATIAL_EMPTY;
    while (i > 1) {
        i /= SPATIAL_CHILDREN;
        size_t left = SPATIAL_CHILDREN * i;
        nodes[i] = spatial_merge(nodes[left], nodes[left + 1]);
    }
    return SPATIAL_OK;
}

size_t spatial_next(const spatial_t *index, spatial_box_t query, size_t start)
{
    if (!index || !index->nodes || start >= index->count || !spatial_valid(query))
        return NN_NONE;
    size_t i = spatial_leaf(index, start);
    /* Start at the largest subtree whose leftmost leaf is the requested slot. */
    while (i % SPATIAL_CHILDREN == 0)
        i /= SPATIAL_CHILDREN;
    for (;;) {
        if (spatial_overlaps(query, index->nodes[i])) {
            if (i >= index->count) {
                if (i < index->first_leaf)
                    i += index->count;
                return i - index->first_leaf;
            }
            i *= SPATIAL_CHILDREN;
            continue;
        }
        /* Skip this whole branch and climb past exhausted right siblings. */
        while (i % SPATIAL_CHILDREN) {
            if (i == 1)
                return NN_NONE;
            i /= SPATIAL_CHILDREN;
        }
        ++i;
    }
}

static bool spatial_valid(spatial_box_t box)
{
    vec3_t a = box.low;
    vec3_t b = box.high;
    return isfinite(a.x) && isfinite(a.y) && isfinite(a.z) &&
           isfinite(b.x) && isfinite(b.y) && isfinite(b.z) &&
           a.x <= b.x && a.y <= b.y && a.z <= b.z;
}

static bool spatial_overlaps(spatial_box_t a, spatial_box_t b)
{
    return a.low.x <= b.high.x && a.high.x >= b.low.x &&
           a.low.y <= b.high.y && a.high.y >= b.low.y &&
           a.low.z <= b.high.z && a.high.z >= b.low.z;
}

static spatial_box_t spatial_merge(spatial_box_t a, spatial_box_t b)
{
    return (spatial_box_t){
        .low = {fminf(a.low.x, b.low.x), fminf(a.low.y, b.low.y), fminf(a.low.z, b.low.z)},
        .high = {fmaxf(a.high.x, b.high.x), fmaxf(a.high.y, b.high.y), fmaxf(a.high.z, b.high.z)}
    };
}

static size_t spatial_leaf(const spatial_t *index, size_t slot)
{
    assert(index && slot < index->count);
    size_t leaf = index->first_leaf + slot;
    if (leaf >= SPATIAL_BOXES_PER_SLOT * index->count)
        leaf -= index->count;
    return leaf;
}
