/* Compare submitted depth inputs before touching the atlas or querying GL state. */

#include <assert.h>
#include <string.h>

#include "render_shadow.h"

/* Save the selected mesh, bent pose, posed radius and depth-affecting material. */
static render_shadow_caster_t render_shadow_key(const draw_entry_t *entry,
                                                const render_pass_t *pass, bool skinned);

/* Palettes can change in place. Never assume a skinned caster has stopped moving. */
static bool render_shadow_same(const render_shadow_caster_t *a, const render_shadow_caster_t *b);

/* Mark every unchanged projection touched by an old or new posed bound. */
static uint32_t render_shadow_touch(const render_shadow_history_t *history,
                                     const render_shadow_caster_t *caster, uint32_t dirty);

/* Refresh the previous list in submission order, including removals at the end. */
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
    return render_shadow_changes(renderer, pass, dirty, all);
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
        .cutout = cutout ? node->texture.id : 0, .cutoff = cutout ? node->material.cutoff : 0
    };
}

static bool render_shadow_same(const render_shadow_caster_t *a, const render_shadow_caster_t *b)
{
    assert(a && b);
    return !a->skinned && !b->skinned && a->generation == b->generation && a->vao == b->vao &&
           a->index_count == b->index_count && a->radius_m == b->radius_m &&
           a->cutout == b->cutout && a->cutoff == b->cutoff &&
           memcmp(a->model.m, b->model.m, sizeof(a->model.m)) == 0;
}

static uint32_t render_shadow_touch(const render_shadow_history_t *history,
                                     const render_shadow_caster_t *caster, uint32_t dirty)
{
    assert(history && caster);
    uint32_t count = history->cascades ? history->cascades : 1;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t bit = 1u << i;
        if (dirty & bit)
            continue;
        mat4_t clip = mat_mul(history->clips[i], caster->model);
        if (render_shadow_visible(clip, caster->radius_m, history->cascades != 0))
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
    size_t count = 0;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->caster)
            continue;
        bool skinned = queue->skin_by_slot[entry->node] != 0;
        render_shadow_caster_t key = render_shadow_key(entry, pass, skinned);
        render_shadow_caster_t *old = &history->casters[count];
        bool present = count < history->count;
        if (dirty != all && (!present || !render_shadow_same(old, &key))) {
            if (present)
                dirty = render_shadow_touch(history, old, dirty);
            dirty = render_shadow_touch(history, &key, dirty);
        }
        *old = key;
        ++count;
    }
    for (size_t i = count; dirty != all && i < history->count; ++i)
        dirty = render_shadow_touch(history, &history->casters[i], dirty);
    history->count = count;
    return dirty;
}
