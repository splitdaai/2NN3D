/* Two formation pilots share a server. Each client predicts only its own ship. */
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "multiplayer.h"
#include "multiplayer_link.h"
#include "nn3d/prediction.h"
#include "nn3d/replica.h"

enum {
    FLIGHT_SEATS = 2,
    FLIGHT_MESSAGES = 2, /* One input and one guide acknowledgement per tick. */
    FLIGHT_SEED = 719,
    FLIGHT_PROTOCOL = 107,
    FLIGHT_STARTUP = 6, /* Buffer 40 ms of latency plus one redundant command. */
    FLIGHT_REDUNDANCY = 2,
    FLIGHT_MAX_LAG_TICKS = 2 * FLIGHT_STARTUP,
    FLIGHT_SEGMENT = 5,
    FLIGHT_SWAP = 300,
    FLIGHT_TICKS = 600,
    FLIGHT_TIMEOUT = FLIGHT_TICKS + SPACESHIP_PILOT_HZ * 5,
    FLIGHT_DRIFT_TICK = 100,
    FLIGHT_BYTES = PACKET_PAYLOAD * SNAPSHOT_HISTORY
};
static const float FLIGHT_STEP_S = 1.0f / (float)SPACESHIP_PILOT_HZ;
static const float FLIGHT_LANE_M[FLIGHT_SEATS] = {-2.25f, 2.25f};
static const float FLIGHT_DRIFT_M = 0.5f;
static const float FLIGHT_TRIM = 0.02f;
static const double FLIGHT_THRESHOLD_M = 0.015;
static const replica_playback_t FLIGHT_PLAYBACK = {
    .ticks_per_second = SPACESHIP_PILOT_HZ, .delay_ticks = 6, .extrapolation_ticks = 2
};

/* Straight formation flight only needs translation, forward speed and gate progress.
 * Keep camera state, padding and host-sized counters off the wire. */
typedef struct {
    vec3_t position;
    float speed_mps;
    float gate;
} flight_row_t;

static const replica_field_t FLIGHT_FIELDS[] = {
    {offsetof(flight_row_t, position), REPLICA_VEC3, 327.67f},
    {offsetof(flight_row_t, speed_mps), REPLICA_FLOAT, 327.67f},
    {offsetof(flight_row_t, gate), REPLICA_FLOAT, 327.67f}
};
static const replica_schema_t FLIGHT_SCHEMA = {
    .type = 1, .object_bytes = sizeof(flight_row_t), .fields = FLIGHT_FIELDS,
    .count = sizeof(FLIGHT_FIELDS) / sizeof(FLIGHT_FIELDS[0])
};

/* Prediction callbacks can only mutate the checkpoint. Retain the first failed command. */
typedef struct {
    spaceship_pilot_t pilot;
    pilot_status_t status;
} flight_checkpoint_t;

typedef struct {
    flight_link_t link;
    nn_ref_t ref;
    prediction_t prediction;
    prediction_buffer_t commands;
    flight_checkpoint_t local;
    flight_checkpoint_t authority;
    replica_track_t remote;
    replica_clock_t clock;
    size_t remote_gate;
    snapshot_t history;
    uint8_t storage[FLIGHT_BYTES];
    size_t index;
    uint32_t manual;
    uint32_t guided;
} flight_seat_t;

typedef struct {
    const gate_course_t *gates;
    server_t server;
    flight_seat_t seats[FLIGHT_SEATS];
    snapshot_t history;
    uint8_t storage[FLIGHT_BYTES];
    uint32_t tick;
    size_t active;
    input_t input;
    bool failed;
} formation_t;

/* Start one room and two independently seeded links with separate receive histories. */
static bool flight_start(formation_t *flight);
/* Reproducible cookie for private in-process peers only. */
static uint64_t flight_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued);
/* The prediction step ABI is void. Store errors in the borrowed checkpoint.
 * The state, command and gate course are required. */
static void flight_move(void *state, const prediction_command_t *command, const void *context);
/* Measure positional divergence from a possibly unaligned saved state. */
static double flight_error(const uint8_t *saved, const void *authority, const void *context);
/* Accept input only through the server's authenticated peer binding. */
static void flight_event(void *context, const server_event_t *event);
/* Simulate the next buffered input and broadcast authoritative flight rows. */
static bool flight_publish(formation_t *flight);
/* Advance virtual time, exchange pending traffic and run one fixed step. */
static bool formation_step(formation_t *flight);
/* Drain at most the capacity of one link endpoint. */
static bool flight_poll(formation_t *flight, flight_seat_t *seat, size_t side);
/* Apply a snapshot to the receiving client's own history. */
static bool flight_receive(flight_seat_t *seat, const net_event_t *event);
/* Reconcile the addressed pilot or queue the wingman for delayed presentation. */
static bool flight_record(flight_seat_t *seat, const uint8_t *row);
/* Predict and send redundant commands, handing manual thrust to the selected seat. */
static bool flight_input(formation_t *flight, flight_seat_t *seat);
/* Sample both pilots at a seat change or for the final render. */
static bool flight_view(const formation_t *flight, spaceship_pilot_t *local,
                        spaceship_pilot_t *remote);
/* Prove that a specific seat exchanged, lost and replayed real input. */
static bool flight_check(const formation_t *flight, const flight_seat_t *seat);

bool spaceship_test_multiplayer(const gate_course_t *gates, spaceship_pilot_t *local,
                                spaceship_pilot_t *remote)
{
    if (!gates || !local || !remote || local == remote)
        return false;
    formation_t *flight = calloc(1, sizeof(*flight));
    if (!flight)
        return false;
    flight->gates = gates;
    bool ok = flight_start(flight);
    for (size_t i = 0; ok && flight->tick < FLIGHT_TICKS && i < FLIGHT_TIMEOUT; i++)
        ok = formation_step(flight);
    ok = ok && flight->tick == FLIGHT_TICKS && flight->active == 1 &&
         flight->seats[0].link.client.session.identity.salt !=
         flight->seats[1].link.client.session.identity.salt;
    for (size_t i = 0; ok && i < FLIGHT_SEATS; i++)
        ok = flight_check(flight, &flight->seats[i]);
    if (ok)
        ok = flight_view(flight, local, remote);
    if (!ok)
        fprintf(stderr, "Spaceship multiplayer failed at input tick %u, seat %zu.\n",
                (unsigned)flight->tick, flight->active);
    for (size_t i = 0; i < FLIGHT_SEATS; i++)
        flight_link_deinit(&flight->seats[i].link);
    free(flight);
    return ok;
}

static bool flight_start(formation_t *flight)
{
    static const server_hooks_t hooks = {.event = flight_event};
    server_cfg_t cfg = {
        .timestep = {.step_s = FLIGHT_STEP_S, .max_steps = 1, .max_frame_s = FLIGHT_STEP_S},
        .hooks = &hooks, .context = flight, .capacity = FLIGHT_SEATS,
        .messages_per_client = FLIGHT_MESSAGES,
        .messages_per_tick = FLIGHT_MESSAGES * FLIGHT_SEATS,
        .admission = {.game = {.protocol = FLIGHT_PROTOCOL, .version = 1}, .cookie = flight_cookie}
    };
    snapshot_layout_t layout = {0};
    if (server_init(&flight->server, cfg) != SERVER_OK ||
        replica_layout(&FLIGHT_SCHEMA, &layout, PACKET_PAYLOAD, FLIGHT_SEATS) != REPLICA_OK ||
        snapshot_init(&flight->history, layout, flight->storage, FLIGHT_BYTES) != SNAPSHOT_OK ||
        input_init(&flight->input, SHIP_MAP) != INPUT_OK)
        return false;
    input_feed_key(&flight->input, INPUT_KEY_W, true);
    for (size_t i = 0; i < FLIGHT_SEATS; i++) {
        flight_seat_t *seat = &flight->seats[i];
        seat->index = i;
        seat->link.game = cfg.admission.game;
        spaceship_pilot_reset(&seat->local.pilot);
        seat->local.pilot.state.motion.position.x = FLIGHT_LANE_M[i];
        seat->authority = seat->local;
        prediction_config_t prediction = {
            .state = &seat->local, .bytes = sizeof(seat->local), .context = flight->gates,
            .step = flight_move, .error = flight_error, .threshold = FLIGHT_THRESHOLD_M
        };
        if (prediction_init(&seat->prediction, &prediction, 0) != PREDICTION_OK ||
            prediction_buffer_init(&seat->commands, 0, 1) != PREDICTION_OK ||
            snapshot_init(&seat->history, layout, seat->storage, FLIGHT_BYTES) != SNAPSHOT_OK ||
            flight_link_init(&seat->link, FLIGHT_SEED + (uint32_t)i) != LINK_OK)
            return false;
    }
    return true;
}

static uint64_t flight_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued)
{
    (void)context;
    return peer.id + nonce + issued + 1;
}

static void flight_move(void *state, const prediction_command_t *command, const void *context)
{
    assert(state && command && context);
    flight_checkpoint_t *checkpoint = state;
    flight_command_t axes = {.throttle = (float)command->forward / (float)PREDICTION_AXIS_MAX};
    if (checkpoint->status == PILOT_OK)
        checkpoint->status = spaceship_replay(&checkpoint->pilot, axes, context, FLIGHT_STEP_S);
}

static double flight_error(const uint8_t *saved, const void *authority, const void *context)
{
    (void)context;
    flight_checkpoint_t prior = {0};
    memcpy(&prior, saved, sizeof(prior));
    const flight_checkpoint_t *actual = authority;
    vec3_t position = actual->pilot.state.motion.position;
    return vec_length(vec_sub(prior.pilot.state.motion.position, position));
}

static void flight_event(void *context, const server_event_t *event)
{
    formation_t *flight = context;
    flight_seat_t *seat = event->client.source.data;
    if (flight->failed)
        return;
    if (event->kind == SERVER_JOIN) {
        seat->ref = event->client.ref;
        flight->failed = flight_link_queue(&seat->link, &flight->server, seat->ref) != LINK_OK;
    } else if (event->kind == SERVER_MESSAGE) {
        prediction_status_t status = prediction_buffer_receive(&seat->commands, event->bytes,
                                                                 event->size);
        flight->failed = status != PREDICTION_OK && status != PREDICTION_STALE;
    } else if (event->kind == SERVER_TICK && flight->tick > FLIGHT_STARTUP) {
        flight->failed = !flight_publish(flight);
    } else if (event->kind == SERVER_LEAVE) {
        flight->failed = true;
    }
}

static bool flight_publish(formation_t *flight)
{
    replica_item_t items[FLIGHT_SEATS] = {0};
    flight_row_t rows[FLIGHT_SEATS] = {0};
    for (uint32_t i = 0; i < FLIGHT_SEATS; i++) {
        flight_seat_t *seat = &flight->seats[i];
        prediction_command_t command = {0};
        if (prediction_buffer_take(&seat->commands, &command) != PREDICTION_OK)
            return false;
        if (command.forward == PREDICTION_AXIS_MAX)
            seat->manual++;
        else if (command.forward > 0)
            seat->guided++;
        flight_move(&seat->authority, &command, flight->gates);
        if (seat->authority.status != PILOT_OK)
            return false;
        const spaceship_pilot_t *pilot = &seat->authority.pilot;
        rows[i] = (flight_row_t){pilot->state.motion.position, pilot->state.motion.speed_mps,
                                 (float)pilot->run.next};
        items[i] = (replica_item_t){.id = i + 1, .op = REPLICA_UPDATE, .object = &rows[i]};
    }
    uint8_t scratch[PACKET_PAYLOAD] = {0};
    replica_queue_t queue = {.items = items, .count = FLIGHT_SEATS, .schema = &FLIGHT_SCHEMA,
                             .scratch = scratch, .capacity = sizeof(scratch)};
    uint8_t wire[PACKET_PAYLOAD] = {0};
    size_t size = 0;
    snapshot_output_t output = {.bytes = wire, .capacity = sizeof(wire), .written = &size};
    snapshot_tick_t stamp = {.tick = flight->tick - FLIGHT_STARTUP};
    if (replica_send(&flight->history, output, &queue, stamp) != REPLICA_OK)
        return false;
    server_payload_t payload = {.bytes = wire, .size = size};
    size_t sent = 0;
    return server_broadcast(&flight->server, &sent, 0, payload) == SERVER_OK &&
           sent == FLIGHT_SEATS;
}

static bool formation_step(formation_t *flight)
{
    uint64_t now_ms = (flight->server.tick + 1) * PACKET_BUDGET_MS / SPACESHIP_PILOT_HZ;
    for (size_t i = 0; i < FLIGHT_SEATS; i++) {
        flight_seat_t *seat = &flight->seats[i];
        if (flight_link_advance(&seat->link, now_ms) != LINK_OK ||
            !flight_poll(flight, seat, FLIGHT_CLIENT) || !flight_poll(flight, seat, FLIGHT_HOST))
            return false;
        if (seat->clock.valid && replica_advance_clock(&seat->clock, 1) != REPLICA_OK)
            return false;
    }
    if (flight->seats[0].link.ready && flight->seats[1].link.ready) {
        flight->tick++;
        if (flight->tick == FLIGHT_SWAP || flight->tick == FLIGHT_SWAP + 1)
            input_feed_key(&flight->input, INPUT_KEY_TAB, flight->tick == FLIGHT_SWAP);
        if (input_is_pressed(&flight->input, SHIP_SEAT)) {
            spaceship_pilot_t local, remote;
            if (!flight_view(flight, &local, &remote))
                return false;
            flight->active = 1 - flight->active;
            if (!flight_view(flight, &local, &remote))
                return false;
        }
        for (size_t i = 0; i < FLIGHT_SEATS; i++)
            if (!flight_input(flight, &flight->seats[i]))
                return false;
        input_end_frame(&flight->input);
    }
    return server_advance(&flight->server, FLIGHT_STEP_S) == SERVER_OK && !flight->failed;
}

static bool flight_poll(formation_t *flight, flight_seat_t *seat, size_t side)
{
    for (size_t i = 0; i < NET_LOOP_PACKETS; i++) {
        net_event_t event = {0};
        net_status_t status = net_poll(seat->link.ends[side], &event);
        if (status == NET_EMPTY)
            return true;
        if (status != NET_OK)
            return false;
        if (side == FLIGHT_HOST) {
            if (flight_link_host(&seat->link, &flight->server, seat, &event) != LINK_OK)
                return false;
        } else if (!flight_receive(seat, &event)) {
            return false;
        }
    }
    return false;
}

static bool flight_receive(flight_seat_t *seat, const net_event_t *event)
{
    packet_message_t message = {0};
    if (flight_link_read(&seat->link, &message, event) != LINK_OK)
        return false;
    if (!message.size)
        return true;
    uint8_t work[PACKET_PAYLOAD] = {0};
    snapshot_scratch_t scratch = {.bytes = work, .capacity = sizeof(work)};
    snapshot_view_t frame = {.bytes = message.data, .size = message.size};
    if (replica_receive(&seat->history, scratch, &FLIGHT_SCHEMA, frame) != REPLICA_OK)
        return false;
    uint32_t tick = 0;
    const uint8_t *rows = snapshot_latest(&seat->history, &tick);
    double rtt = (double)client_stats(&seat->link.client).rtt_ms * (double)SPACESHIP_PILOT_HZ /
                 (double)PACKET_BUDGET_MS;
    if (!rows || replica_observe(&seat->clock, tick, rtt) != REPLICA_OK)
        return false;
    for (size_t i = 0; i < FLIGHT_SEATS; i++)
        if (!flight_record(seat, rows + i * seat->history.layout.stride))
            return false;
    return true;
}

static bool flight_record(flight_seat_t *seat, const uint8_t *row)
{
    flight_row_t sample = {0};
    replica_op_t op = REPLICA_SKIP;
    uint32_t id = 0;
    replica_output_t output = {.id = &id, .op = &op, .object = &sample};
    snapshot_view_t record = {.bytes = row, .size = seat->history.layout.stride};
    if (replica_read(&FLIGHT_SCHEMA, output, record) != REPLICA_OK ||
        op != REPLICA_UPDATE || !id || id > FLIGHT_SEATS ||
        sample.gate < 0 || sample.gate > (float)SPACESHIP_GATE_COUNT)
        return false;
    size_t gate = (size_t)lroundf(sample.gate);
    if (id == seat->index + 1) {
        uint16_t tick = (uint16_t)seat->clock.latest;
        spaceship_pilot_t pilot;
        spaceship_pilot_reset(&pilot);
        pilot.state.motion.position = sample.position;
        pilot.state.motion.speed_mps = sample.speed_mps;
        pilot.run.next = gate;
        pilot.run.elapsed_s = (float)tick * FLIGHT_STEP_S;
        flight_checkpoint_t authority = {.pilot = pilot};
        return prediction_reconcile(&seat->prediction, tick, tick, &authority) == PREDICTION_OK &&
               seat->local.status == PILOT_OK;
    }
    seat->remote_gate = gate;
    replica_pose_t pose = {.position = sample.position, .rotation = quat_identity()};
    pose.velocity.z = -sample.speed_mps;
    return replica_push(&seat->remote, seat->clock.observed, &pose) == REPLICA_OK;
}

static bool flight_input(formation_t *flight, flight_seat_t *seat)
{
    size_t point = (flight->tick / FLIGHT_SEGMENT) % FLIGHT_POINTS;
    float thrust = 1 - FLIGHT_TRIM * (1 + fabsf(seat->link.directions[point].x));
    if (seat->index == flight->active)
        thrust = input_axis(&flight->input, SHIP_THRUST);
    prediction_command_t command = {.tick = (uint16_t)flight->tick};
    command.forward = (int32_t)lroundf(thrust * (float)PREDICTION_AXIS_MAX);
    /* Force a real correction and replay regardless of which datagrams were lost. */
    if (flight->tick == FLIGHT_DRIFT_TICK)
        seat->local.pilot.state.motion.position.x += FLIGHT_DRIFT_M;
    if (prediction_push(&seat->prediction, command) != PREDICTION_OK ||
        seat->local.status != PILOT_OK)
        return false;
    packet_message_t message = {0};
    prediction_output_t output = {.bytes = message.data, .capacity = sizeof(message.data)};
    size_t size = 0;
    if (prediction_pack(&seat->prediction, output, &size, FLIGHT_REDUNDANCY) != PREDICTION_OK)
        return false;
    message.size = (uint16_t)size;
    return flight_link_send(&seat->link, &message) == LINK_OK;
}

static bool flight_view(const formation_t *flight, spaceship_pilot_t *local,
                        spaceship_pilot_t *remote)
{
    const flight_seat_t *seat = &flight->seats[flight->active];
    replica_pose_t pose = {0};
    double estimate = seat->clock.estimate;
    if (replica_sample(&seat->remote, &pose, FLIGHT_PLAYBACK, estimate) != REPLICA_OK)
        return false;
    *local = seat->local.pilot;
    spaceship_pilot_reset(remote);
    remote->state.motion.position = pose.position;
    remote->state.motion.speed_mps = -pose.velocity.z;
    remote->run.next = seat->remote_gate;
    remote->run.elapsed_s = (float)(estimate - FLIGHT_PLAYBACK.delay_ticks) * FLIGHT_STEP_S;
    /* Prediction runs ahead of authority. The wingman trails its authority by
     * a bounded interval even after the two seats swap presentation roles. */
    physics_kinematic_t near_ship = local->state.motion;
    physics_kinematic_t far_ship = remote->state.motion;
    size_t other = 1 - flight->active;
    float lead = seat->authority.pilot.state.motion.position.z - near_ship.position.z;
    float lag = far_ship.position.z - flight->seats[other].authority.pilot.state.motion.position.z;
    float limit_s = (float)FLIGHT_MAX_LAG_TICKS * FLIGHT_STEP_S;
    return lead > 0 && lead < limit_s * near_ship.speed_mps &&
           lag > 0 && lag < limit_s * far_ship.speed_mps &&
           fabsf(near_ship.position.x - FLIGHT_LANE_M[flight->active]) < FLIGHT_THRESHOLD_M &&
           fabsf(far_ship.position.x - FLIGHT_LANE_M[other]) < FLIGHT_THRESHOLD_M &&
           near_ship.speed_mps > 0 && far_ship.speed_mps > 0 &&
           local->run.next == 1 && remote->run.next == 1;
}

static bool flight_check(const formation_t *flight, const flight_seat_t *seat)
{
    server_client_t peer;
    const flight_link_t *link = &seat->link;
    bool connected = server_resolve(&flight->server, &peer, seat->ref) == SERVER_OK &&
        peer.source.data == seat && peer.identity.salt == link->client.session.identity.salt &&
        client_phase(&link->client) == CLIENT_OPEN && delivery_is_idle(&link->guide);
    client_stats_t stats = client_stats(&link->client);
    bool recovered = stats.rtt_ms > 0 && stats.loss > 0 &&
        seat->commands.repeats > 0 && seat->prediction.corrections > 0 &&
        seat->prediction.replayed > 0 &&
        seat->prediction.acknowledged > FLIGHT_TICKS - PREDICTION_WINDOW;
    bool flown = seat->commands.last == FLIGHT_TICKS - FLIGHT_STARTUP &&
        seat->manual > FLIGHT_SWAP / 2 && seat->guided > FLIGHT_SWAP / 2 &&
        seat->authority.pilot.run.next == 1 &&
        seat->authority.pilot.state.motion.position.z < flight->gates->gates[0].center.z;
    if (connected && recovered && flown)
        return true;
    fprintf(stderr, "Pilot %zu failed verification (session %d, recovery %d, flight %d).\n",
            seat->index, connected, recovered, flown);
    return false;
}
