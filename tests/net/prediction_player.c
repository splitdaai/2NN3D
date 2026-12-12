/* One lost input, a late player correction and a query at the old server tick. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/control_replay.h"
#include "nn3d/net.h"
#include "nn3d/prediction.h"

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            fprintf(stderr, "player:%d: %s\n", __LINE__, #expr);             \
            exit(EXIT_FAILURE);                                             \
        }                                                                   \
    } while (0)

enum { FORWARD, STRAFE, JUMP };
enum { CLIENT, SERVER, SIDES };
enum { LOSS = 500, DELAY_MS = 1, TICKS = 2, CORRECTED_X = 1, GROUND_SIDE = 9 };
static const vec3_t SPAWN = {.y = 0.5f};
static const vec3_t BYSTANDER = {.x = 3, .y = 3};
static const float SNAP_M = 2;
static const float STEP_S = 1.0f / 60.0f;
static const float EPSILON = 0.00001f;

typedef struct {
    scene_t scene;
    physics_world_t world;
    control_t control;
    input_t input;
    size_t other;
} player_t;

/* Each peer owns its bindings. Keep large fixtures off the WebAssembly stack. */
static player_t server;
static player_t workspace;
static physics_world_t scratch;
static terrain_t ground;
static prediction_t client;
static prediction_buffer_t inputs;
static physics_history_t history;
static physics_frame_t frames[TICKS + 1];
static scene_t display;

/* Start one controlled sphere on the ground and another sphere in free fall. */
static void player_init(player_t *player);

/* Apply a scripted held axis and a one-shot jump before stepping the world. */
static void player_drive(player_t *player, const prediction_command_t *command);

/* Restore a local checkpoint and predict just that player in disposable storage. */
static void player_predict(void *state, const prediction_command_t *command, const void *context);

/* Compare the saved position at the acknowledged tick. */
static double player_error(const uint8_t *saved, const void *authority, const void *context);

/* Advance prediction and send both recent commands to recover a lost first copy. */
static void player_send(net_t *link, net_peer_t peer, prediction_command_t command);

/* Consume an actual command, advance the full world and retain its query frame. */
static void player_step(uint16_t tick);

/* Rewind through both recorded poses without moving the server's current player. */
static void player_history(void);

/* Smooth the divergence only on a separate display graph. */
static void player_display(vec3_t drawn, const control_state_t *live);

/* Deliver a correction for tick one while the jump is still pending locally. */
static void player_exchange(net_t *pair[SIDES], control_state_t *live);

int main(void)
{
    CHECK(terrain_init_flat(&ground, GROUND_SIDE, 1, 0) == TERRAIN_OK);
    player_init(&workspace);
    player_init(&server);
    control_state_t live = {0};
    CHECK(control_save(&workspace.control, &live) == CONTROL_OK);
    prediction_config_t cfg = {
        .state = &live, .bytes = sizeof(live), .step = player_predict, .error = player_error
    };
    CHECK(prediction_init(&client, &cfg, 0) == PREDICTION_OK);
    CHECK(prediction_buffer_init(&inputs, 0, 0) == PREDICTION_OK);
    CHECK(physics_history_init(&history, frames, TICKS + 1) == PHYSICS_OK);
    CHECK(physics_history_record(&history, &server.world, 0) == PHYSICS_OK);
    net_t *pair[SIDES] = {0};
    /* This seed drops the first send and delivers the redundant second send and reply. */
    net_loop_config_t network = {.seed = 1, .loss = LOSS, .delay_ms = DELAY_MS};
    CHECK(net_loop_create(pair, &network) == NET_OK);
    player_exchange(pair, &live);
    player_history();
    net_destroy(pair[CLIENT]);
    net_destroy(pair[SERVER]);
    terrain_deinit(&ground);
    puts("player replay ok");
    return EXIT_SUCCESS;
}

static void player_init(player_t *player)
{
    assert(player);
    scene_t *scene = &player->scene;
    CHECK(scene_init(scene) == SCENE_OK);
    CHECK(physics_init(&player->world, scene) == PHYSICS_OK);
    size_t node = NN_NONE;
    CHECK(scene_add(scene, &node, NN_NONE) == SCENE_OK);
    CHECK(scene_add(scene, &player->other, NN_NONE) == SCENE_OK);
    CHECK(scene_set_position(scene, node, SPAWN) == SCENE_OK);
    CHECK(scene_set_position(scene, player->other, BYSTANDER) == SCENE_OK);
    scene_update(scene);
    physics_desc_t ball = {.node = node, .shape = PHYSICS_SHAPE_SPHERE,
                           .radius_m = 0.5f, .inverse_mass = 1};
    size_t body = NN_NONE;
    CHECK(physics_add(&player->world, &body, ball) == PHYSICS_OK);
    ball.node = player->other;
    size_t other = NN_NONE;
    CHECK(physics_add(&player->world, &other, ball) == PHYSICS_OK);
    CHECK(input_init(&player->input, (input_map_t){0}) == INPUT_OK);
    input_script_enable(&player->input, true);
    control_cfg_t cfg = {
        .scene = scene, .physics = &player->world, .input = &player->input,
        .actions = {.forward = FORWARD, .strafe = STRAFE, .jump = JUMP},
        .tuning = {.max_speed_mps = 4, .accel_mps2 = 18, .jump_mps = 4}
    };
    CHECK(control_init(&player->control, cfg) == CONTROL_OK);
    CHECK(control_attach(&player->control, node, body, CONTROL_DRIVE_PHYSICS) == CONTROL_OK);
    CHECK(physics_step(&player->world, &ground, STEP_S) == PHYSICS_OK);
    scene_update(scene);
}

static void player_drive(player_t *player, const prediction_command_t *command)
{
    assert(player && command);
    float forward = (float)command->forward / (float)PREDICTION_AXIS_MAX;
    input_script_axis(&player->input, FORWARD, forward);
    input_script_axis(&player->input, JUMP, command->buttons ? 1.0f : 0.0f);
    input_script_press(&player->input, JUMP, command->user[0] != 0);
    CHECK(control_latch(&player->control) == CONTROL_OK);
    CHECK(control_drive(&player->control, STEP_S) == CONTROL_OK);
}

static void player_predict(void *state, const prediction_command_t *command, const void *context)
{
    (void)context;
    control_t *control = &workspace.control;
    CHECK(control_restore(control, state) == CONTROL_OK);
    player_drive(&workspace, command);
    physics_step_context_t step = {.terrain = &ground, .scratch = &scratch};
    CHECK(physics_step_single(&workspace.world, control->body, step, STEP_S) == PHYSICS_OK);
    scene_update(&workspace.scene);
    CHECK(control_save(control, state) == CONTROL_OK);
}

static double player_error(const uint8_t *saved, const void *authority, const void *context)
{
    (void)context;
    control_state_t old = {0};
    memcpy(&old, saved, sizeof(old));
    const control_state_t *now = authority;
    return vec_length(vec_sub(old.position, now->position));
}

static void player_send(net_t *link, net_peer_t peer, prediction_command_t command)
{
    CHECK(prediction_push(&client, command) == PREDICTION_OK);
    uint8_t bytes[PREDICTION_HEADER_BYTES + TICKS * PREDICTION_COMMAND_BYTES] = {0};
    prediction_output_t output = {.bytes = bytes, .capacity = sizeof(bytes)};
    size_t n = 0;
    CHECK(prediction_pack(&client, output, &n, TICKS) == PREDICTION_OK);
    CHECK(net_send(link, peer, bytes, n) == NET_OK);
    CHECK(net_loop_advance(link, DELAY_MS) == NET_OK);
}

static void player_step(uint16_t tick)
{
    prediction_command_t command = {0};
    CHECK(prediction_buffer_take(&inputs, &command) == PREDICTION_OK);
    CHECK(!inputs.synthesized && command.tick == tick);
    if (tick == 1) {
        size_t node = server.control.node.slot;
        vec3_t start = server.scene.nodes[node].position;
        start.x = CORRECTED_X;
        CHECK(scene_set_position_immediate(&server.scene, node, start) == SCENE_OK);
        scene_update(&server.scene);
    }
    player_drive(&server, &command);
    CHECK(physics_step(&server.world, &ground, STEP_S) == PHYSICS_OK);
    scene_update(&server.scene);
    CHECK(physics_history_record(&history, &server.world, tick) == PHYSICS_OK);
}

static void player_exchange(net_t *pair[SIDES], control_state_t *live)
{
    assert(pair && live);
    net_event_t to_client = {0};
    CHECK(net_poll(pair[CLIENT], &to_client) == NET_OK && to_client.kind == NET_CONNECTED);
    net_event_t to_server = {0};
    CHECK(net_poll(pair[SERVER], &to_server) == NET_OK && to_server.kind == NET_CONNECTED);
    float height = workspace.scene.nodes[workspace.other].position.y;
    prediction_command_t walk = {.tick = 1, .forward = PREDICTION_AXIS_MAX};
    prediction_command_t jump = {.tick = 2, .buttons = 1, .user = {1}};
    player_send(pair[CLIENT], to_client.peer, walk);
    CHECK(net_poll(pair[SERVER], &to_server) == NET_EMPTY);
    control_state_t first = *live;
    player_send(pair[CLIENT], to_client.peer, jump);
    vec3_t drawn = live->position;
    CHECK(net_poll(pair[SERVER], &to_server) == NET_OK && to_server.kind == NET_DATAGRAM);
    CHECK(prediction_buffer_receive(&inputs, to_server.bytes, to_server.size) == PREDICTION_OK);
    player_step(1);
    /* Only x differs at tick one. Keep native checkpoints and references local. */
    vec3_t position = server.scene.nodes[server.control.node.slot].position;
    CHECK(position.x == (float)CORRECTED_X && position.z < 0);
    CHECK(position.z == first.position.z && position.y == first.position.y);
    uint8_t reply[] = {(uint8_t)inputs.last, (uint8_t)position.x};
    CHECK(net_send(pair[SERVER], to_server.peer, reply, sizeof(reply)) == NET_OK);
    player_step(2);
    CHECK(net_loop_advance(pair[CLIENT], DELAY_MS) == NET_OK);
    CHECK(net_poll(pair[CLIENT], &to_client) == NET_OK && to_client.kind == NET_DATAGRAM);
    CHECK(to_client.size == sizeof(reply) && to_client.bytes[0] == 1);
    CHECK(to_client.bytes[1] == CORRECTED_X);
    first.position.x = to_client.bytes[1];
    CHECK(prediction_reconcile(&client, 1, to_client.bytes[0], &first) == PREDICTION_OK);
    CHECK(client.corrections == 1 && client.replayed == 1 && client.acknowledged == 1);
    CHECK(workspace.scene.nodes[workspace.other].position.y == height);
    CHECK(server.scene.nodes[server.other].position.y < height);
    player_display(drawn, live);
}

static void player_history(void)
{
    physics_ray_t ray = {.start = {.y = 2}, .delta = {.y = -3}, .ignore_node = NN_NONE};
    physics_segment_hit_t hit = {0};
    physics_rewind_t rewind = {.tick = 0, .ignore = NN_REF_NONE, .sampled = TICKS};
    CHECK(physics_history_cast(&history, &hit, &rewind, ray) == PHYSICS_OK);
    CHECK(rewind.sampled == 0 && hit.body.slot == server.control.body.slot);
    CHECK(hit.body.generation == server.control.body.generation);
    nn_ref_t body = NN_REF_NONE;
    physics_overlaps_t rows = {.bodies = &body, .capacity = 1};
    physics_sphere_t ball = {.center = SPAWN, .radius_m = 0.1f, .ignore_node = NN_NONE};
    CHECK(physics_history_overlap_sphere(&history, &rows, &rewind, ball) == PHYSICS_OK);
    CHECK(rows.count == 1 && body.generation == hit.body.generation && body.slot == hit.body.slot);
    rewind.tick = TICKS;
    CHECK(physics_history_cast(&history, &hit, &rewind, ray) == PHYSICS_OK);
    CHECK(rewind.sampled == TICKS && nn_ref_is_none(hit.body));
    CHECK(physics_history_overlap_sphere(&history, &rows, &rewind, ball) == PHYSICS_OK);
    CHECK(rows.count == 0);
    CHECK(server.scene.nodes[server.control.node.slot].position.x == (float)CORRECTED_X);
}

static void player_display(vec3_t drawn, const control_state_t *live)
{
    assert(live);
    control_state_t actual = {0};
    CHECK(control_save(&server.control, &actual) == CONTROL_OK);
    CHECK(live->ref.generation != actual.ref.generation);
    CHECK(live->position.z < 0 && live->body.velocity_mps.y > 0);
    CHECK(vec_near(live->position, actual.position, EPSILON));
    CHECK(vec_near(live->body.velocity_mps, actual.body.velocity_mps, EPSILON));
    ease_spring_vec_t error = {0};
    CHECK(control_correct(&error, drawn, live->position, SNAP_M) == CONTROL_OK);
    CHECK(scene_interpolate(&workspace.scene, &display, 1) == SCENE_OK);
    control_frame_t frame = {.position = live->position, .frequency_hz = 2, .dt_s = STEP_S};
    CHECK(control_present(&workspace.control, &display, &error, frame) == CONTROL_OK);
    size_t node = workspace.control.node.slot;
    vec3_t shown = {0};
    CHECK(scene_world_position(&display, &shown, node) == SCENE_OK);
    CHECK(drawn.x < shown.x && shown.x < live->position.x);
    CHECK(vec_near(workspace.scene.nodes[node].position, actual.position, EPSILON));
}
