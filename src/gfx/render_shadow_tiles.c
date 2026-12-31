/* Compare submitted depth inputs before touching the atlas or querying GL state. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "render_shadow.h"

enum {
    SHADOW_REGION_Z = 2 * MAT_ORDER,
    SHADOW_REGION_W = MAT_ORDER - 1
};
static const double SHADOW_REGION_HALF = 0.5;

/* Bound an orthographic row's displacement over the local sphere in clip units. */
static double render_shadow_extent(mat4_t clip, size_t row, float radius_m);

/* Expand the current tile's scissor to include another old or new caster. */
static void render_shadow_include(render_shadow_history_t *history, uint32_t layer,
                                  mat4_t clip, float radius_m);

/* Save the selected mesh, bent pose, posed radius and depth-affecting material. */
static render_shadow_caster_t render_shadow_key(const draw_entry_t *entry,
                                                const render_pass_t *pass, bool skinned);

/* Palette and row motion can change depth without changing the node transform. */
static bool render_shadow_same(const render_shadow_caster_t *a, const render_shadow_caster_t *b);

/* Mark every unchanged projection touched by an old or new posed bound. */
static uint32_t render_shadow_touch(render_shadow_history_t *history,
                                    const render_shadow_caster_t *caster, uint32_t dirty,
                                    bool regions);

/* Compare each submitted slot and retire old casters missing from this view. */
static uint32_t render_shadow_changes(renderer_t *renderer, const render_pass_t *pass,
                                       uint32_t dirty, uint32_t all);

bool render_shadow_visible(mat4_t clip, float radius_m, bool fitted)
{
    return fitted ? mat_is_sphere_visible_near_clamped(clip, radius_m)
                  : mat_is_sphere_visible(clip, radius_m);
}

uint32_t render_shadow_tiles(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass && pass->scene);
    shadow_cfg_t cfg = pass->env.shadow;
    render_shadow_history_t *history = &renderer->shadow_history;
    uint32_t count = cfg.cascades ? cfg.cascades : 1;
    assert(count <= SHADOW_MAX_CASCADES);
    uint32_t all = (1u << count) - 1;
    history->region_mask = 0;
    if (cfg.cache_revision == 0) {
        history->revision = 0;
        return all;
    }
    uint32_t dirty = 0;
    if (history->revision != cfg.cache_revision || history->cascades != cfg.cascades ||
        history->tile_px != shadow_tile_size(cfg))
        dirty = all;
    history->revision = cfg.cache_revision;
    history->cascades = cfg.cascades;
    history->tile_px = shadow_tile_size(cfg);
    for (uint32_t i = 0; i < count; ++i) {
        mat4_t clip = cfg.cascades ? renderer->shadow_fit.slices[i].clip : renderer->shadow_clip;
        if (memcmp(history->clips[i].m, clip.m, sizeof(clip.m)) != 0)
            dirty |= 1u << i;
        history->clips[i] = clip;
    }
    uint32_t whole = render_shadow_changes(renderer, pass, dirty, all);
    return whole | history->region_mask;
}

render_shadow_region_t render_shadow_bounds(mat4_t clip, float radius_m, int32_t side)
{
    assert(side > 0);
    render_shadow_region_t full = {.right = side, .top = side};
    /* A perspective divide would invalidate the constant row lengths below. */
    for (size_t i = SHADOW_REGION_W; i < MAT_FLOATS - 1; i += MAT_ORDER) {
        if (clip.m[i] != 0)
            return full;
    }
    if (clip.m[MAT_FLOATS - 1] != 1 || !(radius_m >= 0))
        return full;
    vec3_t center = mat_translation(clip);
    double dx = render_shadow_extent(clip, 0, radius_m);
    double dy = render_shadow_extent(clip, 1, radius_m);
    if (!isfinite(center.x) || !isfinite(center.y) || !isfinite(dx) || !isfinite(dy))
        return full;
    /* Round outwards with one extra texel for vertex rounding at raster edges. */
    double scale = side * SHADOW_REGION_HALF;
    double left = floor((1.0 + center.x - dx) * scale) - 1;
    double right = ceil((1.0 + center.x + dx) * scale) + 1;
    double bottom = floor((1.0 + center.y - dy) * scale) - 1;
    double top = ceil((1.0 + center.y + dy) * scale) + 1;
    if (right <= 0 || top <= 0 || left >= side || bottom >= side)
        return full;
    return (render_shadow_region_t){
        .left = (int32_t)fmax(0, left), .right = (int32_t)fmin(side, right),
        .bottom = (int32_t)fmax(0, bottom), .top = (int32_t)fmin(side, top)
    };
}

static double render_shadow_extent(mat4_t clip, size_t row, float radius_m)
{
    assert(row <= 1);
    double x = clip.m[row];
    double y = clip.m[MAT_ORDER + row];
    double z = clip.m[SHADOW_REGION_Z + row];
    return radius_m * sqrt(x * x + y * y + z * z);
}

static void render_shadow_include(render_shadow_history_t *history, uint32_t layer,
                                  mat4_t clip, float radius_m)
{
    assert(history && layer < SHADOW_MAX_CASCADES);
    render_shadow_region_t bounds = render_shadow_bounds(clip, radius_m, (int32_t)history->tile_px);
    uint32_t bit = 1u << layer;
    render_shadow_region_t *region = &history->regions[layer];
    if (!(history->region_mask & bit)) {
        *region = bounds;
        history->region_mask |= bit;
        return;
    }
    if (bounds.left < region->left)
        region->left = bounds.left;
    if (bounds.bottom < region->bottom)
        region->bottom = bounds.bottom;
    if (bounds.right > region->right)
        region->right = bounds.right;
    if (bounds.top > region->top)
        region->top = bounds.top;
}

static render_shadow_caster_t render_shadow_key(const draw_entry_t *entry,
                                                const render_pass_t *pass, bool skinned)
{
    assert(entry && pass && entry->node < pass->scene->count);
    const scene_node_t *node = &pass->scene->nodes[entry->node];
    bool cutout = node->material.blend == SCENE_CUTOUT;
    return (render_shadow_caster_t){
        .model = entry->model, .radius_m = entry->radius_m, .generation = node->generation,
        .vao = entry->mesh.vao, .index_count = entry->mesh.index_count, .skinned = skinned,
        .repeated = node->detail && node->detail->repeat.count,
        .cutout = cutout ? node->texture.id : 0, .cutoff = cutout ? node->material.cutoff : 0,
        .live = true
    };
}

static bool render_shadow_same(const render_shadow_caster_t *a, const render_shadow_caster_t *b)
{
    assert(a && b);
    return !a->skinned && !b->skinned && !a->repeated && !b->repeated &&
           a->generation == b->generation && a->vao == b->vao &&
           a->index_count == b->index_count && a->radius_m == b->radius_m &&
           a->cutout == b->cutout && a->cutoff == b->cutoff &&
           memcmp(a->model.m, b->model.m, sizeof(a->model.m)) == 0;
}

static uint32_t render_shadow_touch(render_shadow_history_t *history,
                                    const render_shadow_caster_t *caster, uint32_t dirty,
                                    bool regions)
{
    assert(history && caster);
    uint32_t count = history->cascades ? history->cascades : 1;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t bit = 1u << i;
        if (dirty & bit)
            continue;
        mat4_t clip = mat_mul(history->clips[i], caster->model);
        if (!render_shadow_visible(clip, caster->radius_m, history->cascades != 0))
            continue;
        if (regions)
            render_shadow_include(history, i, clip, caster->radius_m);
        else
            dirty |= bit;
    }
    return dirty;
}

static uint32_t render_shadow_changes(renderer_t *renderer, const render_pass_t *pass,
                                       uint32_t dirty, uint32_t all)
{
    assert(renderer && pass);
    render_shadow_history_t *history = &renderer->shadow_history;
    const draw_queue_t *queue = &renderer->queue;
    bool regions = pass->env.shadow.cache_regions;
    history->phase = !history->phase;
    size_t missing = history->count;
    history->count = 0;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->caster)
            continue;
        bool skinned = queue->skin_by_slot[entry->node] != 0;
        render_shadow_caster_t key = render_shadow_key(entry, pass, skinned);
        render_shadow_caster_t *old = &history->casters[entry->node];
        if (dirty != all && (!old->live || !render_shadow_same(old, &key))) {
            if (old->live)
                dirty = render_shadow_touch(history, old, dirty, regions);
            dirty = render_shadow_touch(history, &key, dirty, regions);
        }
        if (old->live)
            --missing;
        *old = key;
        old->phase = history->phase;
        ++history->count;
    }
    for (size_t i = 0; missing && i < SCENE_MAX_NODES; ++i) {
        render_shadow_caster_t *old = &history->casters[i];
        if (!old->live || old->phase == history->phase)
            continue;
        if (dirty != all)
            dirty = render_shadow_touch(history, old, dirty, regions);
        old->live = false;
        --missing;
    }
    assert(!missing);
    return dirty;
}
