/* inspector.c samples a presentation node from the same frame as its queued mesh. */

#include <assert.h>

#include "nn3d/inspector.h"

/* Resolve the prior selection in the borrowed scene. Return NN_NONE for an empty list. */
static size_t inspector_select(const scene_t *scene, nn_ref_t previous, inspector_step_t step);

/* Advance from a valid slot in a nonempty scene, wrapping at either end. */
static size_t inspector_cycle(size_t slot, size_t count, inspector_step_t step);

/* Copy diagnostic values from the selected live slot without keeping scene pointers. */
static inspector_t inspector_snapshot(const scene_node_t *node, size_t slot);

/* Read the submitted level from the borrowed queue. Culled nodes keep zero work. */
static void inspector_read_work(inspector_t *inspector, const draw_queue_t *queue);

inspector_status_t inspector_sample(inspector_t *inspector, const scene_t *scene,
                                    const draw_queue_t *queue, inspector_step_t step)
{
    if (!inspector || !scene || !queue || scene->count > SCENE_MAX_NODES ||
        queue->count > SCENE_MAX_NODES || step < INSPECTOR_STAY || step > INSPECTOR_PREVIOUS)
        return INSPECTOR_ERR_ARG;
    size_t slot = inspector_select(scene, inspector->selected, step);
    if (slot == NN_NONE) {
        *inspector = (inspector_t){.selected = NN_REF_NONE};
        return INSPECTOR_OK;
    }
    *inspector = inspector_snapshot(&scene->nodes[slot], slot);
    inspector_read_work(inspector, queue);
    return INSPECTOR_OK;
}

static size_t inspector_select(const scene_t *scene, nn_ref_t previous, inspector_step_t step)
{
    assert(scene && scene->count <= SCENE_MAX_NODES);
    if (scene->count == 0)
        return NN_NONE;
    size_t slot = 0;
    if (scene_resolve_ref(scene, &slot, previous) != SCENE_OK)
        slot = step == INSPECTOR_PREVIOUS ? scene->count - 1 : 0;
    else if (step != INSPECTOR_STAY)
        slot = inspector_cycle(slot, scene->count, step);
    for (size_t i = 0; i < scene->count; ++i) {
        const scene_node_t *node = &scene->nodes[slot];
        if (node->occupied && mesh_is_live(node->mesh) && node->texture.id)
            return slot;
        slot = inspector_cycle(slot, scene->count, step);
    }
    return NN_NONE;
}

static size_t inspector_cycle(size_t slot, size_t count, inspector_step_t step)
{
    assert(slot < count);
    assert(count <= SCENE_MAX_NODES);
    if (step == INSPECTOR_PREVIOUS)
        return slot == 0 ? count - 1 : slot - 1;
    return slot + 1 == count ? 0 : slot + 1;
}

static inspector_t inspector_snapshot(const scene_node_t *node, size_t slot)
{
    assert(node && node->occupied);
    assert(slot < SCENE_MAX_NODES);
    return (inspector_t){
        .selected = {.slot = slot, .generation = node->generation},
        .parent = node->parent, .position = mat_translation(node->world),
        .material = node->material, .texture = node->texture.id, .visible = node->visible
    };
}

static void inspector_read_work(inspector_t *inspector, const draw_queue_t *queue)
{
    assert(inspector && !nn_ref_is_none(inspector->selected));
    assert(queue && queue->count <= SCENE_MAX_NODES);
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (entry->node != inspector->selected.slot)
            continue;
        inspector->position = mat_translation(entry->model);
        inspector->colour = entry->visible;
        inspector->caster = entry->caster;
        inspector->triangles = entry->mesh.index_count / MESH_TRIANGLE_CORNERS;
        break;
    }
}
