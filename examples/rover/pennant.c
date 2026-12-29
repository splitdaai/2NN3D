/* pennant.c: one animated flag just off the start of the course. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/crowd.h"
#include "nn3d/gltf_gpu.h"
#include "pennant.h"

enum {
    PENNANT_SWAY = 0,
    PENNANT_GUST = 1
};

#ifdef NN3D_ROVER_PENNANT_CROWD
enum { PENNANT_SAMPLES = 32, PENNANT_LINE = 8 };
static const float PENNANT_SPACING_M = 1.5f;
#endif

static const anim_fade_t PENNANT_FADE = {.duration_s = 0.6f, .curve = EASE_SMOOTHSTEP};

/* Stage the bind pose and one scene node while the player borrows the loaded clip. */
static pennant_status_t pennant_add(pennant_t *flag, scene_t *scene, const char *path, vec3_t base);

/* Position the first frame without interpolating from the asset origin. */
static pennant_status_t pennant_place(pennant_t *flag, scene_t *scene, vec3_t base);

/* Apply the same fade weight to the flag's extracted lateral travel as to its pose. */
static pennant_status_t pennant_move(pennant_t *flag, scene_t *scene, float dx_m);

pennant_status_t pennant_toggle(pennant_t *flag, scene_t *scene, const char *path, vec3_t base)
{
    if (!flag || !scene || !path)
        return PENNANT_ERR_ARG;
    if (!flag->asset) {
        pennant_status_t status = pennant_add(flag, scene, path, base);
        if (status != PENNANT_OK)
            pennant_deinit(flag);
        return status;
    }
    size_t node = NN_NONE;
    scene_status_t status = scene_resolve_ref(scene, &node, flag->skin.node);
    if (status != SCENE_OK)
        return PENNANT_ERR_SCENE;
    status = scene_set_visible(scene, node, !flag->visible);
    if (status != SCENE_OK)
        return PENNANT_ERR_SCENE;
    /* The first frame after a pause may have no fixed step to refresh the endpoints. */
    if (!flag->visible) {
        memcpy(flag->previous, flag->current, sizeof(flag->previous));
#ifdef NN3D_ROVER_PENNANT_CROWD
        flag->line_frame = fmodf(flag->line_frame + flag->line_delta, PENNANT_SAMPLES);
        flag->line_delta = 0;
#endif
    }
    flag->visible = !flag->visible;
    return PENNANT_OK;
}

pennant_status_t pennant_gust(pennant_t *flag)
{
    if (!flag)
        return PENNANT_ERR_ARG;
    if (!flag->visible)
        return PENNANT_OK;
    const anim_clip_t *sway = gltf_asset_clip(flag->asset, PENNANT_SWAY);
    const anim_clip_t *gust = gltf_asset_clip(flag->asset, PENNANT_GUST);
    if (!sway || !gust)
        return PENNANT_ERR_ASSET;
    const anim_clip_t *next = flag->player.clip == sway ? gust : sway;
    anim_pose_t saved = {.items = flag->source, .count = PENNANT_JOINTS};
    anim_status_t status = anim_transition_begin(&flag->fade, saved, flag->current, PENNANT_FADE);
    if (status != ANIM_OK)
        return PENNANT_ERR_POSE;
    flag->source_m = flag->offset_m;
    flag->travel_m = 0;
    flag->player = (anim_player_t){.clip = next, .loop = true};
    return PENNANT_OK;
}

pennant_status_t pennant_step(pennant_t *flag, scene_t *scene, float dt_s)
{
    if (!flag || !scene)
        return PENNANT_ERR_ARG;
    if (!flag->visible)
        return PENNANT_OK;
    memcpy(flag->previous, flag->current, sizeof(flag->previous));
    anim_pose_t out = {.items = flag->current, .count = PENNANT_JOINTS};
    anim_motion_t motion = {0};
    anim_status_t status = anim_step(&flag->player, out, &motion, dt_s);
    if (status != ANIM_OK)
        return PENNANT_ERR_POSE;
    if (flag->fade.weight < 1) {
        status = anim_transition_step(&flag->fade, flag->current, flag->current, dt_s);
        if (status != ANIM_OK)
            return PENNANT_ERR_POSE;
    }
#ifdef NN3D_ROVER_PENNANT_CROWD
    const anim_clip_t *sway = gltf_asset_clip(flag->asset, PENNANT_SWAY);
    flag->line_frame = fmodf(flag->line_frame + flag->line_delta, PENNANT_SAMPLES);
    flag->line_delta = dt_s * (float)PENNANT_SAMPLES / sway->duration_s;
#endif
    return pennant_move(flag, scene, motion.translation.x);
}

pennant_status_t pennant_present(pennant_t *flag, render_pass_t *pass, float alpha)
{
    if (!flag || !pass || pass->skin_count)
        return PENNANT_ERR_ARG;
    if (!flag->visible)
        return PENNANT_OK;
    anim_local_t frame[PENNANT_JOINTS] = {0};
    anim_pose_t out = {.items = frame, .count = PENNANT_JOINTS};
    mat4_t model[PENNANT_JOINTS] = {0};
    anim_palette_t palette = {
        .model = model, .skin = flag->matrices, .capacity = PENNANT_JOINTS
    };
    const anim_clip_t *clip = flag->player.clip;
    anim_status_t status = anim_blend(out, flag->previous, flag->current, alpha);
    if (status != ANIM_OK)
        return PENNANT_ERR_POSE;
    status = anim_build_palette(clip->skeleton, palette, frame);
    if (status != ANIM_OK)
        return PENNANT_ERR_POSE;
#ifdef NN3D_ROVER_PENNANT_CROWD
    float clock = flag->line_frame + alpha * flag->line_delta;
    if (pass->crowd_count || crowd_seek(flag->line, clock) != CROWD_OK)
        return PENNANT_ERR_POSE;
    pass->crowds = &flag->line;
    pass->crowd_count = 1;
#endif
    pass->skins = &flag->skin;
    pass->skin_count = 1;
    return PENNANT_OK;
}

void pennant_deinit(pennant_t *flag)
{
    if (!flag)
        return;
#ifdef NN3D_ROVER_PENNANT_CROWD
    crowd_destroy(flag->line);
#endif
    gltf_gpu_destroy(flag->gpu);
    gltf_asset_destroy(flag->asset);
    *flag = (pennant_t){0};
}

static pennant_status_t pennant_add(pennant_t *flag, scene_t *scene, const char *path, vec3_t base)
{
    assert(flag && !flag->asset && scene && path);
    gltf_status_t status = gltf_asset_create(&flag->asset, path);
    if (status != GLTF_OK)
        return PENNANT_ERR_ASSET;
    const anim_clip_t *clip = gltf_asset_clip(flag->asset, PENNANT_SWAY);
    anim_pose_t pose = {.items = flag->current, .count = PENNANT_JOINTS};
    if (!clip || clip->skeleton.count != PENNANT_JOINTS)
        return PENNANT_ERR_ASSET;
    anim_status_t sample = anim_sample(clip, pose, 0, true);
    if (sample != ANIM_OK)
        return PENNANT_ERR_POSE;
    status = gltf_gpu_create(&flag->gpu, flag->asset);
    if (status != GLTF_OK)
        return PENNANT_ERR_UPLOAD;
    memcpy(flag->previous, flag->current, sizeof(flag->previous));
    flag->player = (anim_player_t){.clip = clip, .loop = true};
    flag->fade.weight = 1;
    flag->skin = (render_skin_t){.matrices = flag->matrices, .count = PENNANT_JOINTS};
    return pennant_place(flag, scene, base);
}

static pennant_status_t pennant_place(pennant_t *flag, scene_t *scene, vec3_t base)
{
    assert(flag && flag->asset && flag->gpu && scene);
    gltf_placement_t place = {
        .parent = NN_NONE, .gpu = flag->gpu, .skin_nodes = &flag->skin.node, .skin_capacity = 1
    };
    size_t slots = 0;
    size_t node = NN_NONE;
    gltf_status_t added = gltf_scene_add(scene, &slots, flag->asset, place);
    if (added == GLTF_ERR_CAPACITY)
        return PENNANT_ERR_CAPACITY;
    if (added != GLTF_OK)
        return PENNANT_ERR_SCENE;
    scene_status_t status = scene_resolve_ref(scene, &node, flag->skin.node);
    if (status != SCENE_OK)
        return PENNANT_ERR_SCENE;
    status = scene_set_position_immediate(scene, node, base);
    if (status != SCENE_OK)
        return PENNANT_ERR_SCENE;
    flag->base = base;
    flag->visible = true;
    return PENNANT_OK;
}

static pennant_status_t pennant_move(pennant_t *flag, scene_t *scene, float dx_m)
{
    assert(flag && scene && flag->visible);
    flag->travel_m += dx_m;
    float weight = flag->fade.weight;
    float offset_m = (1 - weight) * flag->source_m + weight * flag->travel_m;
    if (offset_m == flag->offset_m)
        return PENNANT_OK;
    size_t node = NN_NONE;
    scene_status_t status = scene_resolve_ref(scene, &node, flag->skin.node);
    if (status != SCENE_OK)
        return PENNANT_ERR_SCENE;
    vec3_t position = flag->base;
    position.x += offset_m;
    status = scene_set_position(scene, node, position);
    if (status != SCENE_OK)
        return PENNANT_ERR_SCENE;
    flag->offset_m = offset_m;
    return PENNANT_OK;
}

#ifdef NN3D_ROVER_PENNANT_CROWD
pennant_status_t pennant_add_line(pennant_t *flag, const scene_t *scene, const terrain_t *ground)
{
    size_t slot = NN_NONE;
    if (!flag || flag->line || !ground ||
        scene_resolve_ref(scene, &slot, flag->skin.node) != SCENE_OK)
        return PENNANT_ERR_ARG;
    const scene_node_t *node = &scene->nodes[slot];
    const anim_clip_t *clip = gltf_asset_clip(flag->asset, PENNANT_SWAY);
    if (!clip || clip->duration_s <= 0)
        return PENNANT_ERR_ASSET;
    mat4_t atlas[PENNANT_SAMPLES * PENNANT_JOINTS], model[PENNANT_JOINTS];
    anim_local_t local[PENNANT_JOINTS];
    anim_pose_t pose = {.items = local, .count = PENNANT_JOINTS};
    for (size_t i = 0; i < PENNANT_SAMPLES; ++i) {
        float t = clip->duration_s * (float)i / (float)PENNANT_SAMPLES;
        anim_palette_t out = {model, atlas + i * PENNANT_JOINTS, PENNANT_JOINTS};
        if (anim_sample(clip, pose, t, true) != ANIM_OK ||
            anim_build_palette(clip->skeleton, out, local) != ANIM_OK)
            return PENNANT_ERR_POSE;
    }
    crowd_actor_t line[PENNANT_LINE] = {0};
    for (size_t i = 0; i < PENNANT_LINE; ++i) {
        vec3_t p = flag->base;
        p.z -= PENNANT_SPACING_M * (float)(i + 1);
        if (terrain_surface_height(ground, &p.y, p.x, p.z) != TERRAIN_OK)
            return PENNANT_ERR_SCENE;
        line[i].root = (instance_t){.position = p, .tint = node->material.tint, .scale = 1};
        line[i].phase = (float)(i * PENNANT_SAMPLES) / (float)PENNANT_LINE;
    }
    crowd_desc_t desc = {.mesh = node->mesh, .albedo = node->texture,
                         .matrices = atlas, .matrix_count = PENNANT_SAMPLES * PENNANT_JOINTS};
    crowd_t *group = NULL;
    if (crowd_create(&group, desc) != CROWD_OK ||
        crowd_set_actors(group, line, PENNANT_LINE) != CROWD_OK) {
        crowd_destroy(group);
        return PENNANT_ERR_UPLOAD;
    }
    flag->line = group;
    return PENNANT_OK;
}
#endif
