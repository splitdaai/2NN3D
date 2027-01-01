/* render_planar.c: collect main and reflected views and compare capture inputs.
 * Output effects stay out of the key. Only the camera has a reprojection budget. */

#include <assert.h>

#include "render_crowd.h"
#include "render_planar.h"

static const uint64_t RENDER_HASH_OFFSET = UINT64_C(14695981039346656037);
static const uint64_t RENDER_HASH_PRIME = UINT64_C(1099511628211);

/* Mix one field at a time. Never include padding between fields or borrowed pointers. */
static uint64_t render_hash_bytes(uint64_t hash, const void *data, size_t bytes);

/* Include all material factors and map names for a visible draw. */
static uint64_t render_hash_material(uint64_t hash, const scene_material_t *material,
                                     const scene_t *scene);

/* Include optional lighting maps even when the visible sky has the same texture. */
static uint64_t render_hash_probe(uint64_t hash, const skybox_t *probe);

/* Fold in the sky, daylight sample and local lights before shadow attenuation. */
static uint64_t render_hash_lighting(const render_pass_t *pass);

/* Account for sky parameters that can change independently of direct sunlight. */
static uint64_t render_hash_sky(uint64_t hash, const render_pass_t *pass);

/* Capture-space controls only. Tone mapping runs once in the final pass. */
static uint64_t render_hash_appearance(uint64_t hash, const render_pass_t *pass);

/* Track instance submission state without traversing the borrowed instance arrays. */
static uint64_t render_hash_batches(uint64_t hash, const render_pass_t *pass);

/* Include actual selected LODs, world poses and animated palettes in submission order. */
static uint64_t render_hash_queue(uint64_t hash, const draw_queue_t *queue,
                                  const render_pass_t *pass, bool casters);

#define RENDER_HASH(field) hash = render_hash_bytes(hash, &(field), sizeof(field))

render_status_t render_collect_view(renderer_t *renderer, const scene_t *scene,
                                    draw_view_t view, bool reflected)
{
    assert(renderer && scene);
    draw_queue_t *queue = reflected ? &renderer->planar.queue : &renderer->queue;
    if (draw_collect(queue, scene, view) != DRAW_OK) {
        renderer->request_slots = 0;
        return RENDER_ERR_ARG;
    }
    renderer->request_slots = scene->count;
    renderer->planar.collected = reflected;
    return RENDER_OK;
}

size_t render_requested_level(const renderer_t *renderer, nn_ref_t node)
{
    if (!renderer || !node.generation || node.slot >= renderer->request_slots)
        return SCENE_MAX_LODS;
    const draw_history_t *direct = &renderer->queue.history[node.slot];
    const draw_history_t *mirror = &renderer->planar.queue.history[node.slot];
    size_t level = direct->generation == node.generation ? direct->requested : SCENE_MAX_LODS;
    if (renderer->planar.collected && mirror->generation == node.generation &&
        mirror->requested < level)
        level = mirror->requested;
    return level;
}

uint64_t render_planar_content(const renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass && pass->planar);
    const render_env_t *env = &pass->env;
    uint64_t hash = render_hash_appearance(render_hash_lighting(pass), pass);
    RENDER_HASH(env->shadow.strength);
    if (env->shadow.strength > 0) {
        RENDER_HASH(env->shadow.cache_revision);
        RENDER_HASH(env->shadow.filtered);
        RENDER_HASH(env->shadow.bias);
        RENDER_HASH(env->shadow.cascades);
        RENDER_HASH(env->shadow.debug_cascades);
        RENDER_HASH(renderer->shadow_tile_px);
        /* Fitted grids follow the eye. The rotation budget already covers this motion. */
        if (env->shadow.cascades) {
            RENDER_HASH(env->shadow.distance_m);
            RENDER_HASH(env->shadow.split_blend);
        } else {
            RENDER_HASH(env->shadow.center);
            RENDER_HASH(env->shadow.radius_m);
        }
        hash = render_hash_queue(hash, &renderer->queue, pass, true);
    }
    hash = render_hash_batches(hash, pass);
    if (pass->crowd_count)
        RENDER_HASH(pass->crowd_count);
    for (size_t i = 0; i < pass->crowd_count; ++i) {
        const crowd_t *group = pass->crowds[i];
        RENDER_HASH(group->atlas);
        RENDER_HASH(group->revision);
        RENDER_HASH(group->frame);
    }
    return render_hash_queue(hash, &renderer->planar.queue, pass, false);
}

static uint64_t render_hash_appearance(uint64_t hash, const render_pass_t *pass)
{
    const appearance_t *a = pass->appearance;
    RENDER_HASH(a->surface.albedo);
    RENDER_HASH(a->surface.roughness);
    RENDER_HASH(a->surface.dielectric_f0);
    RENDER_HASH(a->lighting.sun);
    RENDER_HASH(a->lighting.sky);
    RENDER_HASH(a->lighting.local);
    RENDER_HASH(a->lighting.light_props);
    RENDER_HASH(pass->clustered_lights);
    RENDER_HASH(a->water.tint);
    RENDER_HASH(a->water.ripple);
    if (a->water.ripple > 0)
        RENDER_HASH(pass->time_s);
    return hash;
}

static uint64_t render_hash_probe(uint64_t hash, const skybox_t *probe)
{
    uint32_t source = probe ? probe->texture.id : 0;
    RENDER_HASH(source);
    if (probe && source) {
        RENDER_HASH(probe->radiance.id);
        RENDER_HASH(probe->response.id);
    }
    return hash;
}

static uint64_t render_hash_lighting(const render_pass_t *pass)
{
    uint64_t hash = RENDER_HASH_OFFSET;
    const render_env_t *env = &pass->env;
    RENDER_HASH(env->clear_color);
    RENDER_HASH(env->fog_color);
    RENDER_HASH(env->light_dir);
    RENDER_HASH(env->sun_color);
    RENDER_HASH(env->sun_intensity);
    RENDER_HASH(env->ambient);
    RENDER_HASH(env->sky_ambient);
    RENDER_HASH(env->sky_intensity);
    RENDER_HASH(env->reflection_strength);
    hash = render_hash_probe(hash, pass->reflection_probe);
    hash = render_hash_sky(hash, pass);
    RENDER_HASH(pass->local_lights.count);
    for (size_t i = 0; i < pass->local_lights.count; i++) {
        const light_t *light = &pass->local_lights.lights[i];
        RENDER_HASH(light->type);
        RENDER_HASH(light->position);
        RENDER_HASH(light->color);
        RENDER_HASH(light->intensity);
        RENDER_HASH(light->range_m);
        if (light->type == LIGHT_SPOT) {
            RENDER_HASH(light->direction);
            RENDER_HASH(light->inner_rad);
            RENDER_HASH(light->outer_rad);
        }
    }
    return hash;
}

static uint64_t render_hash_batches(uint64_t hash, const render_pass_t *pass)
{
    const render_env_t *env = &pass->env;
    RENDER_HASH(env->wind_strength_m);
    if (env->wind_strength_m > 0) {
        RENDER_HASH(env->wind_dir);
        RENDER_HASH(env->wind_time_s);
    }
    RENDER_HASH(pass->batch_count);
    for (size_t i = 0; i < pass->batch_count; i++) {
        const render_batch_t *batch = &pass->batches[i];
        RENDER_HASH(batch->count);
        if (!batch->count)
            continue;
        RENDER_HASH(batch->mesh.vao);
        RENDER_HASH(batch->texture.id);
        const render_resident_t *resident = batch->resident;
        if (resident)
            RENDER_HASH(resident->vbo);
        const render_tints_t *tints = batch->tints;
        if (tints) {
            RENDER_HASH(tints->colors);
            RENDER_HASH(tints->submitted_bytes);
        }
        hash = render_hash_material(hash, &batch->material, pass->scene);
        RENDER_HASH(batch->max_distance_m);
        RENDER_HASH(batch->grass);
        RENDER_HASH(batch->cell_count);
    }
    return hash;
}

static uint64_t render_hash_bytes(uint64_t hash, const void *data, size_t bytes)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < bytes; i++)
        hash = (hash ^ p[i]) * RENDER_HASH_PRIME;
    return hash;
}

static uint64_t render_hash_sky(uint64_t hash, const render_pass_t *pass)
{
    assert(pass);
    const daylight_t *day = pass->daylight;
    if (day) {
        RENDER_HASH(day->colors.zenith);
        RENDER_HASH(day->colors.horizon);
        RENDER_HASH(day->colors.ground);
        RENDER_HASH(day->colors.falloff_per_m);
        RENDER_HASH(day->optics.rayleigh);
        RENDER_HASH(day->optics.mie);
    } else if (pass->sky) {
        RENDER_HASH(pass->sky->texture.id);
    }
    return hash;
}

static uint64_t render_hash_material(uint64_t hash, const scene_material_t *material,
                                     const scene_t *scene)
{
    RENDER_HASH(material->tint);
    RENDER_HASH(material->fog_per_m);
    RENDER_HASH(material->blend);
    RENDER_HASH(material->cutoff);
    RENDER_HASH(material->opacity);
    RENDER_HASH(material->water);
    if (material->grain.strength > 0) {
        RENDER_HASH(material->grain.strength);
        RENDER_HASH(material->grain.cell_m);
        RENDER_HASH(scene->origin.x);
        RENDER_HASH(scene->origin.z);
    }
    RENDER_HASH(material->override_surface);
    if (material->override_surface) {
        RENDER_HASH(material->surface.albedo);
        RENDER_HASH(material->surface.roughness);
        RENDER_HASH(material->surface.dielectric_f0);
    }
    RENDER_HASH(material->ggx);
    if (material->ggx) {
        RENDER_HASH(material->metallic);
        RENDER_HASH(material->roughness);
        RENDER_HASH(material->clearcoat);
        RENDER_HASH(material->clearcoat_roughness);
        RENDER_HASH(material->transmission);
        RENDER_HASH(material->metallic_roughness.id);
        RENDER_HASH(material->occlusion_strength);
        RENDER_HASH(material->normal_map.id);
        RENDER_HASH(material->normal_scale);
        RENDER_HASH(material->emissive);
        RENDER_HASH(material->emissive_strength);
        RENDER_HASH(material->emissive_map.id);
    }
    return hash;
}

static uint64_t render_hash_queue(uint64_t hash, const draw_queue_t *queue,
                                  const render_pass_t *pass, bool casters)
{
    for (size_t i = 0; i < queue->count; i++) {
        const draw_entry_t *entry = &queue->entries[i];
        if (casters ? !entry->caster : !entry->visible || entry->node == pass->planar->node.slot)
            continue;
        const scene_node_t *node = &pass->scene->nodes[entry->node];
        if (node->detail && node->detail->repeat.count) {
            const scene_repeat_t *row = &node->detail->repeat;
            RENDER_HASH(row->count);
            RENDER_HASH(row->step_m);
            RENDER_HASH(row->excursion_m);
            RENDER_HASH(row->speed_rad_s);
            RENDER_HASH(row->stride_rad);
            if (row->speed_rad_s != 0)
                RENDER_HASH(pass->time_s);
        }
        RENDER_HASH(node->generation);
        RENDER_HASH(entry->model.m);
        RENDER_HASH(entry->mesh.vao);
        RENDER_HASH(entry->mesh.index_count);
        RENDER_HASH(entry->radius_m);
        RENDER_HASH(node->texture.id);
        hash = render_hash_material(hash, &node->material, pass->scene);
        size_t palette = queue->skin_by_slot[entry->node];
        RENDER_HASH(palette);
        if (palette) {
            const render_skin_t *skin = &pass->skins[palette - 1];
            for (size_t j = 0; j < skin->count; j++)
                RENDER_HASH(skin->matrices[j].m);
        }
    }
    return hash;
}
