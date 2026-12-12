/* Fixed-step local player on the production prediction, snapshot and loopback paths.
 * This game's snapshot schema excludes pointers, handles, padding and immutable tuning. */

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/control_replay.h"
#include "nn3d/net.h"
#include "nn3d/packet.h"
#include "nn3d/prediction.h"
#include "nn3d/replay.h"
#include "nn3d/snapshot.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "predicted player:%d: %s\n", __LINE__, #test); exit(EXIT_FAILURE); \
} } while (0)

enum {
    STEPS = 600, HZ = 60, SECOND_MS = 1000, LEAD = 160, IMPULSE = 149, COPIES = 6,
    FORWARD = 0, STRAFE, JUMP, LOOK_X, LOOK_Y,
    ACK_BITS = 16, FLAGS_BITS = 8, FLOAT_BITS = 32, FLOATS = 13,
    HEADER = 7, ROW = HEADER + FLOATS * sizeof(float), REPLY = ROW + SNAPSHOT_HEADER_BYTES,
    GROUND = 1, LANDING = 2, LATCHED = 4, RISING = 8, HELD = 16, ALL_FLAGS = 31,
    BUFFER_STEPS = 5, COYOTE_STEPS = 4
};

static const float STEP = 1.0f / (float)HZ;
static const uint32_t START = UINT32_MAX - LEAD + 1u;
static const snapshot_layout_t LAYOUT = {.type = 74, .count = 1, .stride = ROW};

/* The replay ring is local. Only the explicit codec below crosses the link. */
typedef struct {
    control_state_t saved;
    uint16_t ack, pitch;
    bool held;
} player_t;

typedef struct {
    scene_t scene;
    physics_world_t physics;
    control_t control;
    input_t input;
    terrain_t terrain;
    player_t spawn;
} rig_t;

typedef struct {
    snapshot_t history;
    uint8_t rows[SNAPSHOT_HISTORY * ROW];
} stream_t;

typedef struct {
    uint64_t hash;
    uint8_t row[ROW];
} proof_t;

_Static_assert(sizeof(float) * 8 == FLOAT_BITS, "snapshot requires binary32");
_Static_assert(sizeof(player_t) <= PREDICTION_STATE_BYTES, "player fits prediction ring");

static rig_t local, scratch, host, reference;
static physics_world_t isolated;
static prediction_t client;
static prediction_buffer_t server;
static player_t live, actual;
static stream_t tx, rx;
#ifdef __EMSCRIPTEN__
static scene_t display;
#endif
static ease_spring_vec_t offset;
static vec3_t drawn;
#ifndef __EMSCRIPTEN__
static proof_t proof[STEPS + 1];
#endif

/* Create one dynamic sphere and a wall, with scripted jump and movement actions. */
static void setup(rig_t *rig);
/* Prepare disjoint worlds. Only the private prediction workspace shares local identities. */
static void start(double threshold);
/* Release owned terrain fields after a run. */
static void finish(void);
/* Build absolute look and held actions. Tick numbers cross the 16-bit boundary. */
static prediction_command_t command(unsigned frame);
/* Restore the selected player, consume fresh inputs and step its world once. */
static void advance(rig_t *rig, player_t *player, const prediction_command_t *cmd,
                    bool impulse);
/* Replay callback. Only the supplied state is published. Never produce gameplay effects. */
static void predict(void *state, const prediction_command_t *cmd, const void *context);
/* Recover the named controller fields locally without treating padding as data. */
static control_t runtime(const player_t *player);
/* Pack the discrete flags compared during reconciliation. */
static uint32_t flags(const player_t *player, const control_t *control);
/* Compare position and one step of velocity drift, including discrete state divergence. */
static double difference(const uint8_t *saved, const void *authority, const void *context);
/* Transfer one validated row. On read, seed the destination with this peer's spawn. */
static bool transfer(packet_stream_t *stream, player_t *player);
/* Encode a player to exactly ROW bytes. */
static void record(uint8_t *row, player_t player);
#ifdef __EMSCRIPTEN__
/* Decode one complete row over immutable local identity, shape and scale. */
static bool unpack(const uint8_t *row, player_t *player);
/* Reject invalid fields and acknowledgements before the snapshot codec publishes them. */
static bool valid(const uint8_t *row, snapshot_layout_t layout, const void *context);
#else
/* Send a full authoritative snapshot with independent snapshot and command ticks. */
static size_t encode(uint8_t *reply, uint32_t sequence);
#endif
#ifdef __EMSCRIPTEN__
/* Stage the message, then adopt it only if all fields validate. */
static snapshot_status_t decode_frame(const uint8_t *reply, size_t size, uint8_t *staged);
/* Reconcile fresh authority and republish the restored state even for a zero-input tail. */
static bool receive(const uint8_t *reply, size_t size);
/* Apply a correction to the display scene only and return its world displacement. */
static float present(bool corrected);
#else
/* Compute an independent, undelayed full-world trace for every input tick. */
static void baseline(bool impulse);
/* Verify the hash and every encoded controller field against the full reference. */
static void compare(const rig_t *rig, player_t player, unsigned frame);
#endif

static void setup(rig_t *rig)
{
    memset(rig, 0, sizeof(*rig));
    CHECK(scene_init(&rig->scene) == SCENE_OK);
    CHECK(physics_init(&rig->physics, &rig->scene) == PHYSICS_OK);
    CHECK(terrain_init_flat(&rig->terrain, 9, 32, 0) == TERRAIN_OK);
    CHECK(input_init(&rig->input, (input_map_t){0}) == INPUT_OK);
    input_script_enable(&rig->input, true);
    size_t node, body, wall, other;
    CHECK(scene_add(&rig->scene, &node, NN_NONE) == SCENE_OK);
    CHECK(scene_add(&rig->scene, &wall, NN_NONE) == SCENE_OK);
    CHECK(scene_set_position(&rig->scene, node, vec_make(0, 0.5f, 0)) == SCENE_OK);
    CHECK(scene_set_position(&rig->scene, wall, vec_make(0, 1, -2)) == SCENE_OK);
    scene_update(&rig->scene);
    physics_desc_t sphere = {.node = node, .shape = PHYSICS_SHAPE_SPHERE,
                             .radius_m = 0.5f, .inverse_mass = 1, .max_horizontal_mps = 5};
    physics_desc_t box = {.node = wall, .shape = PHYSICS_SHAPE_AABB, .half_m = {5,1,0.25f}};
    CHECK(physics_add(&rig->physics, &body, sphere) == PHYSICS_OK);
    CHECK(physics_add(&rig->physics, &other, box) == PHYSICS_OK);
    control_cfg_t cfg = {
        .scene = &rig->scene, .physics = &rig->physics, .input = &rig->input,
        .actions = {.forward = FORWARD, .strafe = STRAFE, .jump = JUMP,
                    .look_x = LOOK_X, .look_y = LOOK_Y},
        .tuning = {.max_speed_mps = 4, .accel_mps2 = 18, .air_accel_mps2 = 5,
                   .jump_mps = 4, .fall_gravity = 1.4f, .jump_cut = 0.5f,
                   .jump_buffer_steps = BUFFER_STEPS, .coyote_steps = COYOTE_STEPS}
    };
    CHECK(control_init(&rig->control, cfg) == CONTROL_OK);
    CHECK(control_attach(&rig->control, node, body, CONTROL_DRIVE_PHYSICS) == CONTROL_OK);
    CHECK(physics_step(&rig->physics, &rig->terrain, STEP) == PHYSICS_OK);
    scene_update(&rig->scene);
    rig->spawn.ack = (uint16_t)START;
    CHECK(control_save(&rig->control, &rig->spawn.saved) == CONTROL_OK);
}

static void start(double threshold)
{
    setup(&local);
    setup(&host);
    setup(&reference);
    scratch = local;
    scratch.physics.scene = &scratch.scene;
    scratch.control.cfg.scene = &scratch.scene;
    scratch.control.cfg.physics = &scratch.physics;
    scratch.control.cfg.input = &scratch.input;
    live = local.spawn;
    actual = host.spawn;
    CHECK(live.saved.ref.generation != actual.saved.ref.generation);
    drawn = live.saved.position;
    offset = (ease_spring_vec_t){0};
    prediction_config_t cfg = {
        .state = &live, .bytes = sizeof(live), .step = predict,
        .error = difference, .threshold = threshold
    };
    CHECK(prediction_init(&client, &cfg, live.ack) == PREDICTION_OK);
    CHECK(prediction_buffer_init(&server, live.ack, 2) == PREDICTION_OK);
    CHECK(snapshot_init(&tx.history, LAYOUT, tx.rows, sizeof(tx.rows)) == SNAPSHOT_OK);
    CHECK(snapshot_init(&rx.history, LAYOUT, rx.rows, sizeof(rx.rows)) == SNAPSHOT_OK);
}

static void finish(void)
{
    terrain_deinit(&local.terrain);
    terrain_deinit(&host.terrain);
    terrain_deinit(&reference.terrain);
}

static prediction_command_t command(unsigned frame)
{
    unsigned phase = frame % 240;
    int32_t forward = phase < 110 ? PREDICTION_AXIS_MAX : phase < 210 ? 0 : -PREDICTION_AXIS_MAX;
    int32_t strafe = phase > 185 ? 12000 : 0;
    bool held = (phase >= 20 && phase <= 39) || (phase >= 61 && phase <= 72) ||
                (phase >= 155 && phase <= 166);
    return (prediction_command_t){
        .tick = (uint16_t)(START + frame), .forward = forward, .strafe = strafe,
        .yaw = (int16_t)((int)(frame * 113 % 2001) - 1000),
        .pitch = (int16_t)((int)(frame * 39 % 1501) - 750), .buttons = held
    };
}

static void advance(rig_t *rig, player_t *player, const prediction_command_t *cmd,
                    bool impulse)
{
    const bool single = rig == &scratch;
    control_t *control = &rig->control;
    CHECK(cmd->tick == (uint16_t)(player->ack + 1));
    CHECK(cmd->buttons <= 1 && cmd->pitch >= -1000 && cmd->pitch <= 1000);
    if (single)
        CHECK(control_restore(control, &player->saved) == CONTROL_OK);
    const float unit = 1.0f / (float)PREDICTION_AXIS_MAX;
    input_script_axis(&rig->input, FORWARD, (float)cmd->forward * unit);
    input_script_axis(&rig->input, STRAFE, (float)cmd->strafe * unit);
    bool held = cmd->buttons != 0;
    input_script_press(&rig->input, JUMP, held && !player->held);
    input_script_axis(&rig->input, JUMP, held ? 1.0f : 0.0f);
    CHECK(control_latch(control) == CONTROL_OK);
    /* Absolute fixed-tick look keeps video frame pacing out of movement. The camera owns pitch. */
    float yaw = (float)cmd->yaw * 0.0001f;
    CHECK(scene_set_euler_immediate(&rig->scene, control->node.slot,
                                    vec_make(0, yaw, 0)) == SCENE_OK);
    scene_update(&rig->scene);
    CHECK(control_drive(control, STEP) == CONTROL_OK);
    physics_step_context_t step = {.scratch = &isolated, .terrain = &rig->terrain};
    physics_status_t result = single
        ? physics_step_single(&rig->physics, control->body, step, STEP)
        : physics_step(&rig->physics, &rig->terrain, STEP);
    CHECK(result == PHYSICS_OK);
    if (impulse) {
        vec3_t velocity;
        CHECK(physics_velocity(&rig->physics, &velocity, control->body.slot) == PHYSICS_OK);
        velocity.x += 1.5f;
        CHECK(physics_set_velocity(&rig->physics, control->body.slot, velocity) == PHYSICS_OK);
    }
    scene_update(&rig->scene);
    CHECK(control_save(control, &player->saved) == CONTROL_OK);
    player->ack = cmd->tick;
    player->held = held;
    player->pitch = (uint16_t)cmd->pitch;
}

static void predict(void *state, const prediction_command_t *cmd, const void *context)
{
    (void)context;
    advance(&scratch, state, cmd, false);
}

static control_t runtime(const player_t *player)
{
    control_t c = {0};
    memcpy((unsigned char *)&c + offsetof(control_t, jump_latched), player->saved.runtime,
           sizeof(player->saved.runtime));
    return c;
}

static uint32_t flags(const player_t *player, const control_t *control)
{
    const physics_body_t *body = &player->saved.body;
    return (body->on_ground ? GROUND : 0u) | (body->landing_jump ? LANDING : 0u) |
           (control->jump_latched ? LATCHED : 0u) | (control->rising ? RISING : 0u) |
           (player->held ? HELD : 0u);
}

static double difference(const uint8_t *saved, const void *authority, const void *context)
{
    (void)context;
    player_t old;
    memcpy(&old, saved, sizeof(old));
    const player_t *now = authority;
    control_t a = runtime(&old), b = runtime(now);
    CHECK(old.ack == now->ack);
    double position = vec_length(vec_sub(old.saved.position, now->saved.position));
    vec3_t dv = vec_sub(old.saved.body.velocity_mps, now->saved.body.velocity_mps);
    vec3_t dn = vec_sub(old.saved.body.ground_normal, now->saved.body.ground_normal);
    vec3_t dq = vec_sub(old.saved.rotation.imaginary, now->saved.rotation.imaginary);
    double error = fmax(position, STEP * vec_length(dv));
    error = fmax(error, vec_length(dn));
    error = fmax(error, vec_length(dq));
    error = fmax(error, fabs((double)old.saved.rotation.w - now->saved.rotation.w));
    if (old.pitch != now->pitch || flags(&old, &a) != flags(now, &b) ||
        a.coyote_left != b.coyote_left || a.jump_buffer.remaining != b.jump_buffer.remaining)
        error = fmax(error, 1);
    return error;
}

static bool transfer(packet_stream_t *stream, player_t *player)
{
    control_t c = runtime(player);
    uint32_t ack = player->ack, pitch = player->pitch, bits = flags(player, &c);
    if (c.coyote_left > COYOTE_STEPS || c.jump_buffer.remaining > BUFFER_STEPS)
        return false;
    uint32_t grace = (uint32_t)c.coyote_left;
    uint32_t buffer = (uint32_t)c.jump_buffer.remaining;
    if (packet_bits(stream, &ack, ACK_BITS) != PACKET_OK ||
        packet_bits(stream, &pitch, ACK_BITS) != PACKET_OK ||
        packet_bits(stream, &bits, FLAGS_BITS) != PACKET_OK || bits > ALL_FLAGS ||
        packet_bits(stream, &grace, FLAGS_BITS) != PACKET_OK || grace > COYOTE_STEPS ||
        packet_bits(stream, &buffer, FLAGS_BITS) != PACKET_OK || buffer > BUFFER_STEPS ||
        (pitch > 1000 && pitch < UINT16_MAX - 999))
        return false;
    player->ack = (uint16_t)ack;
    player->pitch = (uint16_t)pitch;
    player->held = (bits & HELD) != 0;
    c.coyote_left = grace;
    c.jump_buffer.remaining = buffer;
    c.rising = (bits & RISING) != 0;
    c.jump_latched = (bits & LATCHED) != 0;
    control_state_t *state = &player->saved;
    memcpy(state->runtime, (const unsigned char *)&c + offsetof(control_t, jump_latched),
           sizeof(state->runtime));
    state->body.landing_jump = (bits & LANDING) != 0;
    state->body.on_ground = (bits & GROUND) != 0;
    vec3_t *p = &state->position, *v = &state->body.velocity_mps;
    vec3_t *n = &state->body.ground_normal, *q = &state->rotation.imaginary;
    float *values[FLOATS] = {&p->x, &p->y, &p->z, &v->x, &v->y, &v->z, &n->x, &n->y, &n->z,
                             &q->x, &q->y, &q->z, &state->rotation.w};
    for (size_t i = 0; i < FLOATS; ++i) {
        uint32_t word;
        memcpy(&word, values[i], sizeof(word));
        if (packet_bits(stream, &word, FLOAT_BITS) != PACKET_OK)
            return false;
        memcpy(values[i], &word, sizeof(word));
        if (!isfinite(*values[i]) || fabsf(*values[i]) > 1024)
            return false;
    }
    float w = state->rotation.w;
    return stream->position == ROW * FLAGS_BITS && vec_dot(*n, *n) <= 1.001f &&
           fabsf(vec_dot(*q, *q) + w * w - 1) < 0.001f;
}

static void record(uint8_t *row, player_t player)
{
    packet_stream_t stream = packet_writer(row, ROW);
    CHECK(transfer(&stream, &player));
}

#ifdef __EMSCRIPTEN__
static bool unpack(const uint8_t *row, player_t *player)
{
    packet_stream_t stream = packet_reader(row, ROW);
    *player = local.spawn;
    return transfer(&stream, player);
}

static bool valid(const uint8_t *row, snapshot_layout_t layout, const void *context)
{
    (void)context;
    player_t authority;
    return layout.stride == ROW && unpack(row, &authority) &&
           (uint16_t)(authority.ack - client.acknowledged) <=
           (uint16_t)(client.latest - client.acknowledged);
}

#else
static size_t encode(uint8_t *reply, uint32_t sequence)
{
    uint8_t row[ROW];
    record(row, actual);
    size_t size;
    snapshot_output_t out = {.bytes = reply, .capacity = REPLY, .written = &size};
    snapshot_tick_t stamp = {.tick = sequence};
    snapshot_view_t view = {.bytes = row, .size = ROW};
    CHECK(snapshot_encode(&tx.history, out, stamp, view) == SNAPSHOT_OK && size == REPLY);
    return size;
}

#endif
#ifdef __EMSCRIPTEN__
static snapshot_status_t decode_frame(const uint8_t *reply, size_t size, uint8_t *staged)
{
    static const snapshot_policy_t policy = {.accept = valid};
    snapshot_scratch_t temp = {.bytes = staged, .capacity = ROW};
    snapshot_view_t frame = {.bytes = reply, .size = size};
    snapshot_check_t check = {.policy = &policy};
    return snapshot_decode_checked(&rx.history, temp, frame, check);
}

static bool receive(const uint8_t *reply, size_t size)
{
    uint8_t staged[ROW];
    snapshot_status_t status = decode_frame(reply, size, staged);
    if (status == SNAPSHOT_ERR_ORDER)
        return false;
    CHECK(status == SNAPSHOT_OK);
    player_t authority;
    uint32_t sequence = 0;
    const uint8_t *row = snapshot_latest(&rx.history, &sequence);
    CHECK(row && unpack(row, &authority));
    CHECK(authority.saved.ref.generation == local.control.body.generation);
    CHECK(prediction_reconcile(&client, (uint16_t)sequence, authority.ack, &authority) ==
          PREDICTION_OK);
    CHECK(control_restore(&local.control, &live.saved) == CONTROL_OK);
    return true;
}

static float present(bool corrected)
{
    if (corrected)
        CHECK(control_correct(&offset, drawn, live.saved.position, 1.5f) == CONTROL_OK);
    CHECK(scene_interpolate(&local.scene, &display, 1) == SCENE_OK);
    control_frame_t frame = {.position = live.saved.position, .frequency_hz = 2, .dt_s = STEP};
    CHECK(control_present(&local.control, &display, &offset, frame) == CONTROL_OK);
    vec3_t previous = drawn;
    CHECK(scene_world_position(&display, &drawn, local.control.node.slot) == SCENE_OK);
    return vec_length(vec_sub(previous, drawn));
}

#else
static void baseline(bool impulse)
{
    player_t expected = reference.spawn;
    for (unsigned tick = 1; tick <= STEPS; ++tick) {
        prediction_command_t cmd = command(tick);
        advance(&reference, &expected, &cmd, impulse && tick == IMPULSE);
        CHECK(replay_hash(&reference.physics, &proof[tick].hash) == REPLAY_OK);
        record(proof[tick].row, expected);
    }
}

static void compare(const rig_t *rig, player_t player, unsigned frame)
{
    uint64_t hash;
    uint8_t row[ROW];
    record(row, player);
    CHECK(replay_hash(&rig->physics, &hash) == REPLAY_OK && hash == proof[frame].hash);
    CHECK(!memcmp(row, proof[frame].row, sizeof(row)));
}
#endif
