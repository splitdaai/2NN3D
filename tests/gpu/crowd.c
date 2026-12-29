/* Compare a complete instanced animation against individually skinned draws. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/crowd.h"
#include "nn3d/mesh_gpu.h"

enum { CAST_COLUMNS = 8, CAST_SIZE = 48, CAST_JOINTS = 2, CAST_FRAMES = 2 };

typedef struct {
    crowd_actor_t actors[CAST_SIZE];
    mat4_t atlas[CAST_FRAMES * CAST_JOINTS];
    mat4_t pose[CAST_SIZE][CAST_JOINTS];
    render_skin_t skins[CAST_SIZE];
    camera_t camera;
    render_pass_t pass;
    crowd_t *group;
} cast_t;

/* Set up the same two-joint rig and phase offsets on both rendering paths. */
static bool cast_init(cast_t *cast, scene_t *scene, mesh_t mesh, texture_t white);

/* Build one individual reference draw per actor. */
static bool cast_place(cast_t *cast, scene_t *scene, mesh_t mesh, texture_t white);

/* Invalid ranges, palettes and offsets must not disturb a live batch. */
static bool cast_invalid(cast_t *cast, crowd_desc_t desc);

/* Compare a given fractional frame to independent CPU palette interpolation. */
static bool cast_compare(game_t *game, cast_t *cast, scene_t *scene, float frame);

/* Reject absent groups, then check hiding and reusing the actor buffer. */
static bool cast_hide(game_t *game, cast_t *cast);

/* A bar behind the camera must animate in a stationary mirror. */
static bool cast_reflect(game_t *game, cast_t *cast, gpu_quad_t *quad);

bool gpu_check_crowd(game_t *game, scene_t *scene, mesh_t mesh)
{
    assert(game && scene);
    cast_t *cast = calloc(1, sizeof(*cast));
    if (!cast)
        return false;
    bool passed = cast_init(cast, scene, mesh, game->white);
    const float frames[] = {0, 0.25f, 1, 1.75f, -0.25f, 2};
    for (size_t i = 0; passed && i < sizeof(frames) / sizeof(frames[0]); ++i)
        passed = cast_compare(game, cast, scene, frames[i]);
    if (passed)
        passed = cast_hide(game, cast);
    if (passed) {
        gpu_quad_t *quad = calloc(1, sizeof(*quad));
        passed = quad && cast_reflect(game, cast, quad);
        if (quad)
            mesh_deinit(&quad->mesh);
        free(quad);
    }
    crowd_destroy(cast->group);
    free(cast);
    printf("%s crowd poses, %d individually skinned draws to one\n", passed ? "PASS" : "FAIL",
           CAST_SIZE);
    return passed && render_device_is_ok();
}

static bool cast_init(cast_t *cast, scene_t *scene, mesh_t mesh, texture_t white)
{
    camera_cfg_t cfg = {
        .lens = {.fov_y_rad = 1.570796327f, .near_m = 0.1f, .far_m = 50},
        .chase = {.min_length_m = 1, .terrain_samples = 1}
    };
    size_t eye = NN_NONE;
    if (scene_init(scene) != SCENE_OK || camera_init(&cast->camera, cfg) != CAMERA_OK ||
        scene_add(scene, &eye, NN_NONE) != SCENE_OK ||
        scene_capture_ref(scene, &cast->camera.node, eye) != SCENE_OK)
        return false;
    cast->pass = (render_pass_t){
        .scene = scene, .camera = &cast->camera, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {.light_dir = {.z = -1}, .ambient = 0.5f, .sun_intensity = 0.5f,
                .sun_color = {1, 1, 1}, .exposure = 1, .tone = RENDER_TONE_NONE}
    };
    if (!cast_place(cast, scene, mesh, white))
        return false;
    /* A quarter turn around the upper joint at y=1. */
    for (size_t i = 0; i < CAST_FRAMES * CAST_JOINTS; ++i)
        cast->atlas[i] = mat_identity();
    cast->atlas[3] = (mat4_t){{0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1}};
    crowd_desc_t desc = {
        .mesh = mesh, .albedo = white, .matrices = cast->atlas,
        .matrix_count = CAST_FRAMES * CAST_JOINTS
    };
    return crowd_create(&cast->group, desc) == CROWD_OK &&
           crowd_set_actors(cast->group, cast->actors, CAST_SIZE) == CROWD_OK &&
           cast_invalid(cast, desc);
}

static bool cast_place(cast_t *cast, scene_t *scene, mesh_t mesh, texture_t white)
{
    for (size_t i = 0; i < CAST_SIZE; ++i) {
        float x = (float)(i % CAST_COLUMNS) * 5 - 17;
        float y = (float)(i / CAST_COLUMNS) * 3 - 8;
        instance_t root = {
            .position = {x, y, -16}, .scale = i % 3 ? 1 : 0.5f, .tint = {1, (float)(i % 2), 0}
        };
        vec3_t scale = vec_make(root.scale, root.scale, root.scale);
        mat4_t model = mat_from_trs(root.position, vec_make(0, 0, 0), scale);
        cast->actors[i] = (crowd_actor_t){.root = root, .phase = (float)(i % 8) / 4};
        scene_material_t material = {.tint = root.tint};
        size_t node = NN_NONE;
        if (scene_add(scene, &node, NN_NONE) != SCENE_OK ||
            scene_set_drawable(scene, node, mesh, white) != SCENE_OK ||
            scene_set_material(scene, node, material) != SCENE_OK ||
            scene_set_local(scene, node, model) != SCENE_OK ||
            scene_capture_ref(scene, &cast->skins[i].node, node) != SCENE_OK)
            return false;
        cast->skins[i].matrices = cast->pose[i];
        cast->skins[i].count = CAST_JOINTS;
    }
    return true;
}

static bool cast_invalid(cast_t *cast, crowd_desc_t desc)
{
    crowd_actor_t invalid = cast->actors[0];
    invalid.phase = CAST_FRAMES;
    if (crowd_set_actors(cast->group, &invalid, 1) != CROWD_ERR_ARG ||
        crowd_set_actors(cast->group, NULL, 1) != CROWD_ERR_ARG ||
        crowd_set_actors(cast->group, &invalid, SIZE_MAX) != CROWD_ERR_LIMIT ||
        crowd_seek(cast->group, NAN) != CROWD_ERR_ARG)
        return false;
    invalid.phase = 0;
    invalid.root.scale = 0;
    if (crowd_set_actors(cast->group, &invalid, 1) != CROWD_ERR_ARG)
        return false;
    invalid.root.scale = 1;
    invalid.root.position.x = INFINITY;
    if (crowd_set_actors(cast->group, &invalid, 1) != CROWD_ERR_ARG)
        return false;
    crowd_t *bad = NULL;
    desc.matrix_count = SIZE_MAX - 1;
    if (crowd_create(&bad, desc) != CROWD_ERR_LIMIT || bad)
        return false;
    desc.matrix_count = 1;
    if (crowd_create(&bad, desc) != CROWD_ERR_ARG || bad)
        return false;
    mat4_t broken[] = {mat_identity(), mat_identity()};
    broken[1].m[3] = 1;
    desc.matrix_count = CAST_JOINTS;
    desc.matrices = broken;
    if (crowd_create(&bad, desc) != CROWD_ERR_ARG || bad)
        return false;
    broken[1] = mat_identity();
    broken[1].m[0] = NAN;
    return crowd_create(&bad, desc) == CROWD_ERR_ARG && !bad;
}

static bool cast_compare(game_t *game, cast_t *cast, scene_t *scene, float frame)
{
    render_pass_t pass = cast->pass;
    for (size_t i = 0; i < CAST_SIZE; ++i) {
        float f = fmodf(frame + cast->actors[i].phase + (float)CAST_FRAMES, CAST_FRAMES);
        float weight = f <= 1 ? f : (float)CAST_FRAMES - f;
        cast->pose[i][0] = mat_identity();
        for (size_t j = 0; j < MAT_FLOATS; ++j)
            cast->pose[i][1].m[j] = (1 - weight) * cast->atlas[1].m[j] +
                                    weight * cast->atlas[3].m[j];
        if (scene_set_visible(scene, cast->skins[i].node.slot, true) != SCENE_OK)
            return false;
    }
    scene_update(scene);
    pass.skins = cast->skins;
    pass.skin_count = CAST_SIZE;
    if (gpu_read_pass(&game->renderer, &game->baseline, &pass) != GPU_OK ||
        game->renderer.stats.draw_calls != CAST_SIZE + GPU_OUTPUT_DRAWS)
        return false;
    uint64_t triangles = game->renderer.stats.triangles;
    for (size_t i = 0; i < CAST_SIZE; ++i)
        if (scene_set_visible(scene, cast->skins[i].node.slot, false) != SCENE_OK)
            return false;
    scene_update(scene);
    pass = cast->pass;
    pass.crowds = &cast->group;
    pass.crowd_count = 1;
    if (crowd_seek(cast->group, frame) != CROWD_OK ||
        gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        game->renderer.stats.draw_calls != 1 + GPU_OUTPUT_DRAWS ||
        game->renderer.stats.instances_drawn != CAST_SIZE ||
        game->renderer.stats.triangles != triangles)
        return false;
    return !memcmp(&game->candidate, &game->baseline, sizeof(game->baseline));
}

static bool cast_hide(game_t *game, cast_t *cast)
{
    render_pass_t pass = cast->pass;
    pass.crowd_count = 1;
    if (render_draw(&game->renderer, &pass) != RENDER_ERR_ARG)
        return false;
    pass.crowds = &cast->group;
    if (crowd_set_actors(cast->group, NULL, 0) != CROWD_OK ||
        gpu_read_pass(&game->renderer, &game->candidate, &pass) != GPU_OK ||
        game->renderer.stats.instances_drawn != 0 ||
        !memcmp(&game->candidate, &game->baseline, sizeof(game->baseline)))
        return false;
    return crowd_set_actors(cast->group, cast->actors, CAST_SIZE) == CROWD_OK &&
           gpu_read_pass(&game->renderer, &game->candidate, &pass) == GPU_OK &&
           !memcmp(&game->candidate, &game->baseline, sizeof(game->baseline));
}

static bool cast_reflect(game_t *game, cast_t *cast, gpu_quad_t *quad)
{
    planar_surface_t mirror = {.point = {0, 0, -3}, .normal = {0, 0, 1}, .strength = 1};
    crowd_actor_t actor = {
        .root = {.position = {0, -1, 1}, .scale = 1, .yaw_rad = MAT_PI, .tint = {1, 0, 0}}
    };
    if (gpu_quad_init(quad, game, vec_make(2, 1, -3)) != GPU_OK ||
        scene_capture_ref(&quad->scene, &mirror.node, quad->surface) != SCENE_OK ||
        crowd_set_actors(cast->group, &actor, 1) != CROWD_OK ||
        crowd_seek(cast->group, 0) != CROWD_OK)
        return false;
    render_pass_t pass = cast->pass;
    pass.camera = &quad->camera;
    pass.scene = &quad->scene;
    pass.planar = &mirror;
    pass.crowds = &cast->group;
    pass.crowd_count = 1;
    renderer_t *renderer = &game->renderer;
    uint64_t first = renderer->planar.captures + 1;
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK ||
        render_draw(renderer, &pass) != RENDER_OK || renderer->planar.captures != first ||
        crowd_seek(cast->group, 1) != CROWD_OK ||
        gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK ||
        renderer->planar.captures != first + 1 ||
        !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return false;
    actor.root.position.x += 1;
    return crowd_set_actors(cast->group, &actor, 1) == CROWD_OK &&
           gpu_read_pass(renderer, &game->baseline, &pass) == GPU_OK &&
           renderer->planar.captures == first + 2 &&
           memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}
