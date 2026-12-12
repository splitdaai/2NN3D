/* Replays a controller pushing a box and jumping on flat ground through the public core API. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>

#include "nn3d/control.h"
#include "nn3d/replay.h"
#include "nn3d/timestep.h"

enum {
    DRIVER_FORWARD, DRIVER_STRAFE, DRIVER_JUMP, DRIVER_ACTIONS,
    DRIVER_STEPS = 300, DRIVER_CHECKPOINT = 60,
    DRIVER_ACTOR = 0, DRIVER_BOX, DRIVER_BODIES
};

static const replay_config_t DRIVER_CONFIG = { .step_s = 1.0f / 60.0f, .actions = DRIVER_ACTIONS };
static const vec3_t DRIVER_HALF_M = { .x = 0.5f, .y = 0.5f, .z = 0.5f };
static const float DRIVER_SLOP_M = 0.01f; /* Terrain contact slop used by the solver. */
static const float DRIVER_SPEED_EPS_MPS = 0.00001f;
static const uint64_t DRIVER_EXPECTED[DRIVER_STEPS / DRIVER_CHECKPOINT] = {
    UINT64_C(0x727ddbef16f77a89), UINT64_C(0xc4eda6704cf5dade), UINT64_C(0x8a2546cb18103a92),
    UINT64_C(0x747550afef60c694), UINT64_C(0x67200fd2e9d37bd3)
};

typedef struct {
    scene_t scene;
    physics_world_t physics;
    terrain_t terrain;
    input_t input;
    control_t control;
    size_t nodes[DRIVER_BODIES];
    size_t bodies[DRIVER_BODIES];
    size_t head;
    bool jumped;
    bool pushed;
} driver_t;

/* Static test storage keeps the scene and recordings off the small WebAssembly stack. */
static driver_t driver;
static replay_step_t steps[DRIVER_STEPS];
static uint64_t first_run[DRIVER_STEPS];
static uint64_t second_run[DRIVER_STEPS];

/* Builds a fresh world. Caller always releases terrain, including on failure. */
static bool driver_init(driver_t *rig);

/* Adds one dynamic, speed-limited box standing on the terrain. */
static bool driver_body(driver_t *rig, size_t index, float z);

/* Plays every tick with either one step per frame or alternating empty and multi-step frames. */
static bool driver_run(driver_t *rig, uint64_t *hashes, const replay_t *replay, bool grouped);

/* Applies exactly the recorded absolute look and actions, then advances and checks one tick. */
static bool driver_tick(driver_t *rig, uint64_t *hash, const replay_t *replay, size_t index);

/* Checks finite transforms and per-body terrain clearance and horizontal speed. */
static bool driver_is_valid(const driver_t *rig);

/* Runs from a clean scene and releases its terrain on every path. */
static bool driver_play(uint64_t *hashes, const replay_t *replay, bool grouped);

/* Compares raw state at every tick and verifies the five checked-in checkpoints. */
static bool driver_check_hashes(void);

/* The C runtime supplies the fixture path as argv[1]. */
int main(int argc, char **argv)
{
    replay_t replay = {0};
    if (argc != 2 || replay_init(&replay, steps, DRIVER_STEPS, DRIVER_CONFIG) != REPLAY_OK ||
        replay_load(&replay, argv[1]) != REPLAY_OK || replay.count != DRIVER_STEPS) {
        fprintf(stderr, "Cannot load the 300-step fixture\n");
        return 1;
    }
    if (!driver_play(first_run, &replay, false) || !driver_play(second_run, &replay, true) ||
        !driver_check_hashes())
        return 1;
    replay.steps[DRIVER_STEPS - 1].axes[DRIVER_FORWARD] = 1;
    if (!driver_play(second_run, &replay, true) ||
        second_run[DRIVER_STEPS - 1] == first_run[DRIVER_STEPS - 1]) {
        fprintf(stderr, "Changed forward input must change the final state\n");
        return 1;
    }
    printf("Matched %d raw step hashes across frame schedules. Changed input diverged.\n",
           DRIVER_STEPS);
    return 0;
}

static bool driver_init(driver_t *rig)
{
    assert(rig != NULL);
    *rig = (driver_t){0};
    if (scene_init(&rig->scene) != SCENE_OK ||
        physics_init(&rig->physics, &rig->scene) != PHYSICS_OK ||
        terrain_init_flat(&rig->terrain, TERRAIN_MIN_GRID, 64, 0) != TERRAIN_OK ||
        input_init(&rig->input, (input_map_t){0}) != INPUT_OK)
        return false;
    if (!driver_body(rig, DRIVER_ACTOR, 0) || !driver_body(rig, DRIVER_BOX, -2) ||
        scene_add(&rig->scene, &rig->head, rig->nodes[DRIVER_ACTOR]) != SCENE_OK)
        return false;
    control_cfg_t cfg = {
        .scene = &rig->scene, .physics = &rig->physics, .input = &rig->input,
        .actions = { .forward = DRIVER_FORWARD, .strafe = DRIVER_STRAFE, .jump = DRIVER_JUMP },
        .tuning = { .accel_mps2 = 16, .jump_mps = 5 }
    };
    return control_init(&rig->control, cfg) == CONTROL_OK &&
           control_attach(&rig->control, rig->nodes[DRIVER_ACTOR], rig->bodies[DRIVER_ACTOR],
                          CONTROL_DRIVE_PHYSICS) == CONTROL_OK;
}

static bool driver_body(driver_t *rig, size_t index, float z)
{
    assert(rig != NULL && index < DRIVER_BODIES);
    size_t node = 0;
    if (scene_add(&rig->scene, &node, NN_NONE) != SCENE_OK ||
        scene_set_position(&rig->scene, node, vec_make(0, DRIVER_HALF_M.y, z)) != SCENE_OK)
        return false;
    rig->nodes[index] = node;
    physics_desc_t desc = { .node = node, .shape = PHYSICS_SHAPE_AABB, .half_m = DRIVER_HALF_M,
                            .inverse_mass = 1, .max_horizontal_mps = 4 };
    return physics_add(&rig->physics, &rig->bodies[index], desc) == PHYSICS_OK;
}

static bool driver_run(driver_t *rig, uint64_t *hashes, const replay_t *replay, bool grouped)
{
    assert(rig != NULL && hashes != NULL && replay->count == DRIVER_STEPS);
    static const float frames[] = { 0.25f, 0.5f, 3.25f };
    timestep_cfg_t cfg = { .step_s = replay->config.step_s, .max_frame_s = 0.25f, .max_steps = 5 };
    timestep_t time = {0};
    if (timestep_init(&time, cfg) != TIMESTEP_OK)
        return false;
    bool empty_frame = false;
    bool multi_step_frame = false;
    size_t tick = 0;
    for (size_t frame = 0; frame < DRIVER_STEPS && tick < replay->count; frame++) {
        float interval = grouped ? frames[frame % (sizeof(frames) / sizeof(frames[0]))] : 1;
        size_t count = 0;
        if (timestep_advance(&time, &count, interval * cfg.step_s) != TIMESTEP_OK)
            return false;
        empty_frame |= count == 0;
        multi_step_frame |= count > 1;
        for (size_t i = 0; i < count && tick < replay->count; i++, tick++) {
            if (!driver_tick(rig, &hashes[tick], replay, tick)) {
                fprintf(stderr, "Invalid simulation at tick %zu\n", tick + 1);
                return false;
            }
        }
        input_end_frame(&rig->input);
    }
    return tick == replay->count && rig->jumped && rig->pushed &&
           empty_frame == grouped && multi_step_frame == grouped;
}

static bool driver_tick(driver_t *rig, uint64_t *hash, const replay_t *replay, size_t index)
{
    assert(rig != NULL && hash != NULL);
    replay_look_t look = {0};
    if (replay_apply(replay, &rig->input, &look, index) != REPLAY_OK ||
        scene_set_euler(&rig->scene, rig->nodes[DRIVER_ACTOR], vec_make(0, look.yaw_rad, 0))
            != SCENE_OK ||
        scene_set_euler(&rig->scene, rig->head, vec_make(look.pitch_rad, 0, 0)) != SCENE_OK)
        return false;
    scene_update(&rig->scene);
    float dt = replay->config.step_s;
    if (control_latch(&rig->control) != CONTROL_OK || control_drive(&rig->control, dt) != CONTROL_OK
        || physics_step(&rig->physics, &rig->terrain, dt) != PHYSICS_OK)
        return false;
    scene_update(&rig->scene);
    if (rig->scene.nodes[rig->nodes[DRIVER_ACTOR]].position.y > 1)
        rig->jumped = true;
    if (rig->scene.nodes[rig->nodes[DRIVER_BOX]].position.z < -3)
        rig->pushed = true;
    return driver_is_valid(rig) && replay_hash(&rig->physics, hash) == REPLAY_OK;
}

static bool driver_is_valid(const driver_t *rig)
{
    assert(rig != NULL);
    for (size_t i = 0; i < rig->scene.count; i++) {
        const mat4_t *local = &rig->scene.nodes[i].local;
        for (size_t j = 0; j < MAT_FLOATS; j++) {
            if (!isfinite(local->m[j]))
                return false;
        }
    }
    for (size_t i = 0; i < DRIVER_BODIES; i++) {
        const physics_body_t *body = &rig->physics.bodies[rig->bodies[i]];
        vec3_t position = rig->scene.nodes[rig->nodes[i]].position;
        vec3_t velocity = body->velocity_mps;
        float ground = 0;
        if (terrain_surface_height(&rig->terrain, &ground, position.x, position.z) != TERRAIN_OK ||
            position.y - body->half_m.y < ground - DRIVER_SLOP_M || !isfinite(velocity.y))
            return false;
        float speed = vec_length(vec_make(velocity.x, 0, velocity.z));
        if (!isfinite(speed) || speed > body->max_horizontal_mps + DRIVER_SPEED_EPS_MPS)
            return false;
    }
    return true;
}

static bool driver_play(uint64_t *hashes, const replay_t *replay, bool grouped)
{
    bool valid = driver_init(&driver) && driver_run(&driver, hashes, replay, grouped);
    terrain_deinit(&driver.terrain);
    if (!valid)
        fprintf(stderr, "Replay must complete with valid bodies, a jump and a pushed box\n");
    return valid;
}

static bool driver_check_hashes(void)
{
    bool valid = true;
    for (size_t i = 0; i < DRIVER_STEPS; i++) {
        if (first_run[i] != second_run[i]) {
            fprintf(stderr, "Raw hashes differ at tick %zu\n", i + 1);
            return false;
        }
        if ((i + 1) % DRIVER_CHECKPOINT != 0)
            continue;
        uint64_t expected = DRIVER_EXPECTED[i / DRIVER_CHECKPOINT];
        printf("Tick %zu hash %016" PRIx64 " expected %016" PRIx64 "\n",
               i + 1, first_run[i], expected);
        if (first_run[i] != expected)
            valid = false;
    }
    return valid;
}
