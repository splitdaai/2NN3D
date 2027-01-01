/* Read back ballistic motion and additive overlap against an opaque black card. */
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/particle_gpu.h"

enum {
    JET_COUNT = 3,
    JET_CENTER = (GPU_HEIGHT / 2) * GPU_WIDTH + GPU_WIDTH / 2,
    JET_HOT = 200,
    JET_COLD = 2
};

/* Verify transactional updates on a live system with a borrowed active descriptor. */
static bool jet_invalid(particle_gpu_t *system, particle_jet_t jet);

/* Capture two colours in front of the card and a third behind, then disable them. */
static bool jet_depth(game_t *game, particle_gpu_t *system, render_pass_t pass);

/* Check a moving jet at known phases, including a complete period of rewind. */
static bool jet_motion(game_t *game, particle_gpu_t *system, render_pass_t pass);

/* Check the borrowed fixture's jet appears only in the main view. Fail on draw or pixel errors. */
static bool jet_mirror(game_t *game, particle_gpu_t *system, render_pass_t pass, size_t surface);

gpu_status_t gpu_check_particles(game_t *game)
{
    assert(game);
    gpu_quad_t *quad = calloc(1, sizeof(*quad));
    if (!quad)
        return GPU_ERR_ALLOC;
    particle_gpu_t *system = NULL;
    gpu_status_t status = gpu_quad_init(quad, game, vec_make(2, 1, -3));
    if (status == GPU_OK && particle_gpu_create(&system, JET_COUNT) != PARTICLE_GPU_OK)
        status = GPU_ERR_RENDER;
    if (status == GPU_OK) {
        render_pass_t pass = {
            .scene = &quad->scene, .camera = &quad->camera, .particles = system,
            .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
            .env = {.exposure = 1, .tone = RENDER_TONE_NONE, .light_dir = {0, -1, 0}}
        };
        if (!jet_depth(game, system, pass) || !jet_motion(game, system, pass) ||
            !jet_mirror(game, system, pass, quad->surface))
            status = GPU_ERR_PICTURE;
    }
    particle_gpu_destroy(system);
    mesh_deinit(&quad->mesh);
    free(quad);
    return status;
}

static bool jet_invalid(particle_gpu_t *system, particle_jet_t jet)
{
    assert(system);
    if (particle_gpu_set(system, NULL, 1) != PARTICLE_GPU_ERR_ARG ||
        particle_gpu_set(system, &jet, JET_COUNT + 1) != PARTICLE_GPU_ERR_LIMIT)
        return false;
    particle_jet_t pair[] = {jet, jet};
    pair[1].count = PARTICLE_GPU_LIMIT;
    if (particle_gpu_set(system, pair, 2) != PARTICLE_GPU_ERR_LIMIT)
        return false;
    pair[1] = jet;
    pair[1].world.m[0] = NAN;
    if (particle_gpu_set(system, pair, 2) != PARTICLE_GPU_ERR_ARG)
        return false;
    jet.time_s = INFINITY;
    if (particle_gpu_set(system, &jet, 1) != PARTICLE_GPU_ERR_ARG)
        return false;
    jet.time_s = 0;
    jet.lifetime_s = 0;
    return particle_gpu_set(system, &jet, 1) == PARTICLE_GPU_ERR_ARG;
}

static bool jet_depth(game_t *game, particle_gpu_t *system, render_pass_t pass)
{
    assert(game && system);
    particle_jet_t red = {
        .world = mat_translate(vec_make(0, 0, -2)), .radiance = {2, 0, 0},
        .radius_m = 0.2f, .count = 1, .lifetime_s = 1
    };
    particle_jet_t jets[JET_COUNT] = {red, red, red};
    jets[1].world = mat_translate(vec_make(0, 0, -2.5f));
    jets[1].radiance = vec_make(0, 2, 0);
    jets[2].world = mat_translate(vec_make(0, 0, -4));
    jets[2].radiance = vec_make(0, 0, 2);
    renderer_t *renderer = &game->renderer;
    if (gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK)
        return false;
    perf_render_t base = renderer->stats;
    if (particle_gpu_set(system, jets, JET_COUNT) != PARTICLE_GPU_OK ||
        !jet_invalid(system, red) || gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    const uint8_t *center = game->candidate.pixels[JET_CENTER];
    if (center[0] < JET_HOT || center[1] < JET_HOT || center[2] > JET_COLD ||
        renderer->stats.instances_drawn != JET_COUNT ||
        renderer->stats.triangles != base.triangles + 2 * JET_COUNT ||
        renderer->stats.draw_calls != base.draw_calls + JET_COUNT ||
        renderer->stats.stream_bytes != base.stream_bytes)
        return false;
    return particle_gpu_set(system, NULL, 0) == PARTICLE_GPU_OK &&
           gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           renderer->stats.draw_calls == base.draw_calls &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static bool jet_motion(game_t *game, particle_gpu_t *system, render_pass_t pass)
{
    assert(game && system);
    particle_jet_t jet = {
        .world = mat_translate(vec_make(0, 0, -2)), .radiance = {2, 0, 0},
        .velocity_mps = {2, 0, 0}, .acceleration_mps2 = {-8, 0, 0},
        .radius_m = 0.1f, .count = 1, .lifetime_s = 1
    };
    pass.force_rgba8 = true;
    renderer_t *renderer = &game->renderer;
    if (particle_gpu_set(system, &jet, 1) != PARTICLE_GPU_OK ||
        gpu_read_pass(renderer, &game->baseline, &pass) != GPU_OK ||
        game->baseline.pixels[JET_CENTER][0] < JET_HOT)
        return false;
    /* Halfway through its lifetime at t=0, the particle is at x=0. At a quarter
     * lifetime it moves to x=0.25 m, 23 pixels right with this lens and depth. */
    jet.time_s = 0.75;
    if (particle_gpu_set(system, &jet, 1) != PARTICLE_GPU_OK ||
        gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK ||
        game->candidate.pixels[JET_CENTER][0] > JET_COLD ||
        game->candidate.pixels[JET_CENTER + 23][0] < JET_HOT)
        return false;
    jet.time_s = 1;
    return particle_gpu_set(system, &jet, 1) == PARTICLE_GPU_OK &&
           gpu_read_pass(renderer, &game->candidate, &pass) == GPU_OK &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static bool jet_mirror(game_t *game, particle_gpu_t *system, render_pass_t pass, size_t surface)
{
    assert(game && system);
    assert(pass.scene && pass.particles == system);
    planar_surface_t mirror = {
        .point = {0, 0, -3}, .normal = {0, 0, 1}, .strength = 1, .preset = PLANAR_ULTRA
    };
    if (scene_capture_ref(pass.scene, &mirror.node, surface) != SCENE_OK)
        return false;
    pass.planar = &mirror;
    pass.env.clear_color = vec_make(0, 0, 1);
    particle_jet_t jet = {
        .world = mat_translate(vec_make(0.5f, 0, -2)), .radiance = {2, 0, 0},
        .radius_m = 0.1f, .count = 1, .lifetime_s = 1
    };
    renderer_t *renderer = &game->renderer;
    uint64_t captures = renderer->planar.captures;
    if (particle_gpu_set(system, &jet, 1) != PARTICLE_GPU_OK ||
        gpu_read_pass(renderer, &game->candidate, &pass) != GPU_OK)
        return false;
    /* At 2 m the jet is 46 px right of centre. Its image at 4 m would be 23 px right.
     * Count submissions too because reversed winding can cull a billboard in the capture. */
    const uint8_t *reflected = game->candidate.pixels[JET_CENTER + 23];
    return renderer->planar.captures == captures + 1 && renderer->stats.instances_drawn == 1 &&
           game->candidate.pixels[JET_CENTER + 46][0] >= JET_HOT &&
           reflected[2] >= JET_HOT && reflected[0] <= JET_COLD;
}
