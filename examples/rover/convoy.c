/* convoy.c: two predicted drivers sharing a fixed-tick room on the practice course. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "convoy.h"
#include "convoy_link.h"
#include "nn3d/mat.h"
#include "nn3d/prediction.h"
#include "nn3d/replica.h"

enum {
    CONVOY_DRIVERS = 2,
    CONVOY_MESSAGES = 2, /* One input and one guide acknowledgement per tick. */
    CONVOY_SEED = 719,
    CONVOY_PROTOCOL = 107,
    CONVOY_STARTUP = 3,
    CONVOY_REDUNDANCY = 2,
    CONVOY_HOLD = 1,
    CONVOY_SEGMENT = 5,
    CONVOY_BRAKE = 0, /* Analog pedal in the command payload. */
    CONVOY_RESET = 1, /* A press must not repeat after a dropped packet. */
    CONVOY_WHEEL_TURNS = 64,
    CONVOY_ROOM = 0,
    CONVOY_ROW_HEIGHT = 22,
    CONVOY_PERCENT = 100,
    CONVOY_BYTES = PACKET_PAYLOAD * SNAPSHOT_HISTORY
};
static const float CONVOY_SEPARATION = 3;
static const double CONVOY_THRESHOLD = 0.015;
static const replica_playback_t CONVOY_PLAYBACK = {
    .ticks_per_second = ROVER_SIM_HZ, .delay_ticks = 6, .extrapolation_ticks = 2
};

/* The same bounded inputs and complete state drive both prediction and replay. */
typedef struct {
    float step_s;
    vec3_t spawn;
    physics_bounds_t bounds;
    float radius_m;
    float period_m; /* Whole wheel turns, so wrapping never changes the displayed spin. */
} convoy_motion_t;

typedef struct {
    vec3_t position;
    control_vehicle_motion_t drive;
    uint8_t teleport;
    bool failed; /* Prediction callbacks have no status return. Never sent on the wire. */
} convoy_car_t;

/* Each channel covers the course, speed caps, wrapped yaw, steering or signed wheel travel. */
static const replica_field_t CONVOY_FIELDS[] = {
    {.offset = offsetof(convoy_car_t, position), .kind = REPLICA_VEC3, .extent = 32},
    {.offset = offsetof(convoy_car_t, drive.velocity_mps), .kind = REPLICA_VEC3, .extent = 16},
    {.offset = offsetof(convoy_car_t, drive.yaw_rad), .kind = REPLICA_FLOAT, .extent = 4},
    {.offset = offsetof(convoy_car_t, drive.steer_rad), .kind = REPLICA_FLOAT, .extent = 1},
    {.offset = offsetof(convoy_car_t, drive.distance_m), .kind = REPLICA_FLOAT, .extent = 128},
    {.offset = offsetof(convoy_car_t, teleport), .kind = REPLICA_FLAG}
};
static const replica_schema_t CONVOY_SCHEMA = {
    .type = CONVOY_PROTOCOL, .object_bytes = sizeof(convoy_car_t), .fields = CONVOY_FIELDS,
    .count = sizeof(CONVOY_FIELDS) / sizeof(CONVOY_FIELDS[0])
};

typedef struct {
    replica_pose_t root;
    wheel_motion_t wheels;
} convoy_pose_t;

/* Each driver predicts its own state and buffers only the other car for presentation. */
typedef struct {
    convoy_link_t link;
    convoy_motion_t motion;
    prediction_t prediction;
    prediction_buffer_t commands;
    prediction_stats_t stats;
    convoy_car_t local;
    convoy_car_t authority;
    replica_track_t remote;
    replica_track_t axle;
    replica_clock_t clock;
    snapshot_t history;
    uint8_t storage[CONVOY_BYTES];
    size_t index;
} convoy_driver_t;

struct convoy {
    demo_t *demo;
    wheel_rig_t ghost;
    size_t active;
    server_t server;
    convoy_driver_t drivers[CONVOY_DRIVERS];
    snapshot_t history;
    uint8_t storage[CONVOY_BYTES];
    bool reset;
    uint32_t tick;
    rover_status_t status;
};

/* Start the borrowed room and its two loopback clients. */
static rover_status_t convoy_start(convoy_t *convoy, float step_s);
/* Set up the network endpoints with the player truck's bounds and wheel radius. */
static rover_status_t convoy_drivers(convoy_t *convoy, snapshot_layout_t layout, float step_s);
/* Build the second articulated truck on its first received pose. */
static rover_status_t convoy_add_ghost(convoy_t *convoy);
/* Initialize one driver with disjoint receive history. */
static rover_status_t convoy_driver_init(convoy_driver_t *driver, snapshot_layout_t layout);
/* Reproducible test cookie for in-process peers only. Never use on a public listener. */
static uint64_t convoy_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued);
/* Advance one bounded planar state identically on client and host. */
static void convoy_move(void *state, const prediction_command_t *command, const void *context);
/* Limit planar motion to the course, accumulating only actual wheel travel. */
static void convoy_integrate(convoy_car_t *car, const convoy_motion_t *motion, float distance_m);
/* Compare vehicle state in metres without assuming alignment of saved bytes. */
static double convoy_error(const uint8_t *saved, const void *authority, const void *context);
/* Route borrowed server events, latching failures for the fixed-step caller. */
static void convoy_event(void *context, const server_event_t *event);
/* Simulate the next authority tick after initial buffering. */
static rover_status_t convoy_publish(convoy_t *convoy);
/* Advance one authoritative car, skipping one-shot inputs on a repeated command. */
static rover_status_t convoy_advance_car(convoy_driver_t *driver);
/* Drain one endpoint, bounded by the loopback queue capacity. */
static rover_status_t convoy_poll(convoy_t *convoy, convoy_driver_t *driver, size_t side);
/* Route one event to its receiving endpoint. */
static rover_status_t convoy_dispatch(convoy_t *convoy, convoy_driver_t *driver, size_t side,
                                       const net_event_t *event);
/* Decode a borrowed room snapshot into the driver's private histories. */
static rover_status_t convoy_receive(convoy_driver_t *driver, const net_event_t *event);
/* Reconcile a local row or append a delayed remote pose. */
static rover_status_t convoy_record(convoy_driver_t *driver, const uint8_t *row);
/* Turn a simulated planar car into a presentation pose. */
static replica_pose_t convoy_root(const convoy_car_t *car);
/* Queue the body and wheel orientation on the same delayed clock. */
static rover_status_t convoy_track(convoy_driver_t *driver, const convoy_car_t *car);
/* Send one predicted command plus recent inputs for loss recovery. */
static rover_status_t convoy_input(convoy_t *convoy, convoy_driver_t *driver);
/* Select manual steering or the reliable autopilot guide. */
static rover_status_t convoy_command(const convoy_t *convoy, prediction_command_t *out,
                                      const convoy_driver_t *driver);
/* Steer toward the next heading on the host's circular course. */
static control_vehicle_command_t convoy_guide(const convoy_driver_t *driver, uint32_t tick);
/* Present the selected driver's predicted state and the other driver's delayed replica. */
static rover_status_t convoy_present(convoy_t *convoy);
/* Sample both cars without advancing either clock. A seat switch replaces both endpoints. */
static rover_status_t convoy_show(convoy_t *convoy, bool snap);
/* Sample the other seat's delayed body and wheel pose at the same instant. */
static rover_status_t convoy_sample(const convoy_driver_t *driver, convoy_pose_t *out);
/* Project onto the terrain. Replace both endpoints on a seat change or teleport. */
static rover_status_t convoy_place(const demo_t *demo, const wheel_rig_t *rig, convoy_pose_t pose,
                                   bool switched);
/* Move and turn one node. A snap replaces both interpolation endpoints. */
static scene_status_t convoy_set_pose(scene_t *scene, size_t node, replica_pose_t pose,
                                      bool snap);
/* Lift a planar position in place. A failed terrain sample leaves it unchanged. */
static rover_status_t convoy_project(const demo_t *demo, vec3_t *position);
/* Refresh per-second counters on one link. */
static rover_status_t convoy_measure(convoy_driver_t *driver);

rover_status_t convoy_create(convoy_t **out, demo_t *demo, float step_s)
{
    if (!out)
        return ROVER_ERR_ARG;
    *out = NULL;
    if (!demo || !demo->host.scene || !demo->host.physics || !demo->rig.count ||
        !isfinite(step_s) || !(step_s > 0))
        return ROVER_ERR_ARG;
    convoy_t *convoy = calloc(1, sizeof(*convoy));
    if (!convoy)
        return ROVER_ERR_BOOT;
    convoy->demo = demo;
    rover_status_t status = convoy_start(convoy, step_s);
    if (status != ROVER_OK) {
        convoy_destroy(convoy);
        return status;
    }
    *out = convoy;
    return ROVER_OK;
}

void convoy_destroy(convoy_t *convoy)
{
    if (!convoy)
        return;
    for (size_t i = 0; i < CONVOY_DRIVERS; i++)
        convoy_link_deinit(&convoy->drivers[i].link);
    /* Return the borrowed reset point to the first seat. */
    if (convoy->active != 0)
        convoy->demo->player.spawn = convoy->drivers[0].motion.spawn;
    free(convoy);
}

rover_status_t convoy_step(convoy_t *convoy)
{
    if (!convoy)
        return ROVER_ERR_ARG;
    uint64_t next = convoy->server.tick + 1;
    uint64_t now_ms = next * PACKET_BUDGET_MS / ROVER_SIM_HZ;
    for (size_t i = 0; i < CONVOY_DRIVERS; i++) {
        convoy_driver_t *driver = &convoy->drivers[i];
        ROVER_TRY(convoy_link_advance(&driver->link, now_ms));
        ROVER_TRY(convoy_poll(convoy, driver, CONVOY_CLIENT));
        ROVER_TRY(convoy_poll(convoy, driver, CONVOY_HOST));
        if (next % ROVER_SIM_HZ == 0)
            ROVER_TRY(convoy_measure(driver));
    }
    if (convoy->drivers[0].link.ready && convoy->drivers[1].link.ready) {
        convoy->tick++;
        for (size_t i = 0; i < CONVOY_DRIVERS; i++)
            ROVER_TRY(convoy_input(convoy, &convoy->drivers[i]));
    }
    convoy->reset = false;
    server_status_t status = server_advance(&convoy->server, convoy->server.cfg.timestep.step_s);
    if (status != SERVER_OK || convoy->status != ROVER_OK)
        return ROVER_ERR_STEP;
    return convoy_present(convoy);
}

void convoy_latch(convoy_t *convoy, const input_t *in)
{
    if (!convoy || !in || convoy->status != ROVER_OK)
        return;
    if (input_is_pressed(in, DEMO_ACTION_RESET))
        convoy->reset = true;
    if (!in->pressed[INPUT_KEY_TAB] || !convoy_is_live(convoy))
        return;
    convoy->active = 1 - convoy->active;
    /* demo_reset may run before the next tick. Use this seat's spawn even then. */
    vec3_t spawn = convoy->drivers[convoy->active].motion.spawn;
    if (convoy_project(convoy->demo, &spawn) != ROVER_OK) {
        convoy->status = ROVER_ERR_STEP;
        return;
    }
    convoy->demo->player.spawn = spawn;
    convoy->status = convoy_show(convoy, true);
}

rover_status_t convoy_draw(const convoy_t *convoy, renderer_t *renderer, hud_view_t view)
{
    if (!convoy || !renderer)
        return ROVER_ERR_ARG;
    static const hud_rect_t panel = {.x = 16, .y = 52, .width = 410, .height = 54};
    static const vec3_t background = {.x = 0.04f, .y = 0.09f, .z = 0.13f};
    static const hud_text_style_t heading = {
        .x = 24, .y = 61, .pixel_size = 2, .color = {.x = 1, .y = 1, .z = 1}
    };
    static const vec3_t accent = {.x = 0.45f, .y = 0.94f, .z = 0.84f};
    render_status_t status = render_draw_hud_rect(renderer, view, panel, background);
    if (status != RENDER_OK)
        return ROVER_ERR_DRAW;
    const convoy_driver_t *driver = &convoy->drivers[convoy->active];
    const convoy_link_t *link = &driver->link;
    char text[HUD_MAX_CHARS + 1] = {0};
    client_stats_t stats = client_stats(&link->client);
    double loss = stats.loss * (double)CONVOY_PERCENT;
    snprintf(text, sizeof(text), "P%zu  RTT %" PRIu64 " MS  LOSS %.1f PCT  %zu B/S",
             convoy->active + 1, stats.rtt_ms, loss,
             link->bytes_per_s);
    status = render_draw_hud_text(renderer, view, text, heading);
    if (status != RENDER_OK)
        return ROVER_ERR_DRAW;
    hud_text_style_t line = heading;
    line.y += (float)CONVOY_ROW_HEIGHT;
    line.color = accent;
    snprintf(text, sizeof(text), "PRED %.1f/S  ERR %.3f M  REPEAT %" PRIu64,
             driver->stats.corrections_per_s, driver->stats.mean_error, driver->stats.repeats);
    const char *label = convoy_is_live(convoy) ? text : "CONNECTING - DOWNLOADING GUIDE";
    status = render_draw_hud_text(renderer, view, label, line);
    return status == RENDER_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

bool convoy_is_live(const convoy_t *convoy)
{
    return convoy && convoy->drivers[0].remote.count && convoy->drivers[1].remote.count;
}

const wheel_rig_t *convoy_remote_rig(const convoy_t *convoy)
{
    return convoy && convoy->ghost.count ? &convoy->ghost : NULL;
}

static rover_status_t convoy_start(convoy_t *convoy, float step_s)
{
    assert(convoy && convoy->demo);
    static const server_hooks_t hooks = {.event = convoy_event};
    server_cfg_t cfg = {
        .timestep = {.step_s = step_s, .max_steps = 1, .max_frame_s = step_s},
        .hooks = &hooks, .context = convoy, .capacity = CONVOY_DRIVERS,
        .messages_per_client = CONVOY_MESSAGES,
        .messages_per_tick = CONVOY_MESSAGES * CONVOY_DRIVERS,
        .admission = {.game = {.protocol = CONVOY_PROTOCOL, .version = 1}, .cookie = convoy_cookie}
    };
    server_status_t started = server_init(&convoy->server, cfg);
    if (started != SERVER_OK)
        return ROVER_ERR_BOOT;
    snapshot_layout_t layout = {0};
    replica_status_t result = replica_layout(&CONVOY_SCHEMA, &layout, PACKET_PAYLOAD,
                                               CONVOY_DRIVERS);
    if (result != REPLICA_OK)
        return ROVER_ERR_BOOT;
    snapshot_status_t history = snapshot_init(&convoy->history, layout, convoy->storage,
                                               sizeof(convoy->storage));
    if (history != SNAPSHOT_OK)
        return ROVER_ERR_BOOT;
    return convoy_drivers(convoy, layout, step_s);
}

static rover_status_t convoy_drivers(convoy_t *convoy, snapshot_layout_t layout, float step_s)
{
    assert(convoy && convoy->demo && step_s > 0);
    const demo_t *demo = convoy->demo;
    const physics_world_t *world = demo->host.physics;
    const physics_body_t *body = &world->bodies[demo->player.body];
    if (!body->bounded || body->shape != PHYSICS_SHAPE_AABB)
        return ROVER_ERR_BOOT;
    float radius = demo->rig.wheels[0].radius_m;
    convoy_motion_t motion = {
        .step_s = step_s, .spawn = demo->player.spawn, .bounds = body->centre_bounds,
        .radius_m = radius, .period_m = (MAT_PI + MAT_PI) * radius * (float)CONVOY_WHEEL_TURNS
    };
    for (size_t i = 0; i < CONVOY_DRIVERS; i++) {
        convoy_driver_t *driver = &convoy->drivers[i];
        driver->index = i;
        driver->motion = motion;
        driver->motion.spawn.x += (float)i * CONVOY_SEPARATION;
        driver->link.game = convoy->server.cfg.admission.game;
        rover_status_t status = convoy_driver_init(driver, layout);
        if (status != ROVER_OK)
            return status;
    }
    return ROVER_OK;
}

static rover_status_t convoy_add_ghost(convoy_t *convoy)
{
    assert(convoy && convoy->demo && !convoy->ghost.count);
    /* Hiding an empty anchor would leave its drawable descendants visible at the origin. */
    size_t root = NN_NONE;
    demo_status_t status = demo_add_truck(convoy->demo, &convoy->ghost, &root);
    return status == DEMO_OK ? ROVER_OK : ROVER_ERR_BOOT;
}

static rover_status_t convoy_driver_init(convoy_driver_t *driver, snapshot_layout_t layout)
{
    assert(driver && driver->index < CONVOY_DRIVERS);
    driver->local = (convoy_car_t){.position = driver->motion.spawn};
    driver->authority = driver->local;
    prediction_config_t cfg = {
        .state = &driver->local, .bytes = sizeof(driver->local), .context = &driver->motion,
        .step = convoy_move, .error = convoy_error, .threshold = CONVOY_THRESHOLD
    };
    prediction_status_t status = prediction_init(&driver->prediction, &cfg, 0);
    if (status != PREDICTION_OK)
        return ROVER_ERR_BOOT;
    status = prediction_buffer_init(&driver->commands, 0, CONVOY_HOLD);
    if (status != PREDICTION_OK)
        return ROVER_ERR_BOOT;
    snapshot_status_t history = snapshot_init(&driver->history, layout, driver->storage,
                                               sizeof(driver->storage));
    if (history != SNAPSHOT_OK)
        return ROVER_ERR_BOOT;
    return convoy_link_init(&driver->link, CONVOY_SEED + (uint32_t)driver->index);
}

static uint64_t convoy_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued)
{
    (void)context;
    return peer.id + nonce + issued + 1;
}

static void convoy_move(void *state, const prediction_command_t *command, const void *context)
{
    assert(state && command && context);
    convoy_car_t *car = state;
    const convoy_motion_t *motion = context;
    if (command->user[CONVOY_RESET]) {
        *car = (convoy_car_t){.position = motion->spawn, .teleport = 1};
        return;
    }
    control_vehicle_command_t input = {
        .throttle = (float)command->forward / (float)PREDICTION_AXIS_MAX,
        .steer = (float)command->strafe / (float)PREDICTION_AXIS_MAX,
        .brake = (float)command->user[CONVOY_BRAKE] / (float)UINT8_MAX,
        .parking_brake = command->buttons != 0
    };
    float distance = car->drive.distance_m;
    control_status_t status = control_vehicle_advance(&car->drive, &DEMO_TRUCK_DRIVE, input,
                                                       motion->step_s);
    if (status != CONTROL_OK) {
        car->failed = true;
        return;
    }
    convoy_integrate(car, motion, distance);
}

static void convoy_integrate(convoy_car_t *car, const convoy_motion_t *motion, float distance_m)
{
    assert(car && motion && motion->period_m > 0);
    control_vehicle_motion_t *drive = &car->drive;
    physics_bounds_t limits = motion->bounds;
    vec3_t before = car->position;
    vec3_t next = vec_add(before, vec_scale(drive->velocity_mps, motion->step_s));
    car->position.x = vec_clampf(next.x, limits.min_x, limits.max_x);
    car->position.z = vec_clampf(next.z, limits.min_z, limits.max_z);
    if (car->position.x != next.x)
        drive->velocity_mps.x = 0;
    if (car->position.z != next.z)
        drive->velocity_mps.z = 0;
    drive->yaw_rad = remainderf(drive->yaw_rad, MAT_PI + MAT_PI);
    float moved = control_vehicle_moved(before, car->position, drive->yaw_rad);
    drive->distance_m = remainderf(distance_m + moved, motion->period_m);
    car->teleport = 0;
}

static double convoy_error(const uint8_t *saved, const void *authority, const void *context)
{
    assert(saved && authority && context);
    convoy_car_t prior = {0};
    memcpy(&prior, saved, sizeof(prior));
    const convoy_car_t *actual = authority;
    const convoy_motion_t *motion = context;
    const control_vehicle_motion_t *a = &actual->drive;
    const control_vehicle_motion_t *b = &prior.drive;
    float yaw = remainderf(a->yaw_rad - b->yaw_rad, MAT_PI + MAT_PI);
    float steering = fabsf(a->steer_rad - b->steer_rad);
    float travel = remainderf(a->distance_m - b->distance_m, motion->period_m);
    float velocity = vec_length(vec_sub(a->velocity_mps, b->velocity_mps));
    float position = vec_length(vec_sub(prior.position, actual->position));
    float angle = fmaxf(fabsf(yaw), steering) * DEMO_TRUCK_DRIVE.wheelbase_m;
    return fmaxf(fmaxf(position, angle), fmaxf(fabsf(travel), velocity * motion->step_s));
}

static void convoy_event(void *context, const server_event_t *event)
{
    convoy_t *convoy = context;
    assert(convoy && event);
    convoy_driver_t *driver = event->client.source.data;
    if (convoy->status != ROVER_OK)
        return;
    if (event->kind == SERVER_JOIN)
        convoy->status = convoy_link_queue(&driver->link, &convoy->server, event->client.ref);
    if (event->kind == SERVER_MESSAGE) {
        prediction_status_t result = prediction_buffer_receive(&driver->commands, event->bytes,
                                                                 event->size);
        if (result != PREDICTION_OK && result != PREDICTION_STALE)
            convoy->status = ROVER_ERR_STEP;
    }
    if (event->kind == SERVER_TICK && convoy->tick > CONVOY_STARTUP)
        convoy->status = convoy_publish(convoy);
    if (event->kind == SERVER_LEAVE)
        convoy->status = ROVER_ERR_STEP;
}

static rover_status_t convoy_publish(convoy_t *convoy)
{
    assert(convoy && convoy->tick > CONVOY_STARTUP);
    replica_item_t items[CONVOY_DRIVERS] = {0};
    for (uint32_t i = 0; i < CONVOY_DRIVERS; i++) {
        convoy_driver_t *driver = &convoy->drivers[i];
        ROVER_TRY(convoy_advance_car(driver));
        items[i] = (replica_item_t){.id = i + 1, .op = REPLICA_UPDATE,
                                    .object = &driver->authority};
    }
    uint8_t scratch[PACKET_PAYLOAD] = {0};
    replica_queue_t queue = {.items = items, .count = CONVOY_DRIVERS, .schema = &CONVOY_SCHEMA,
                             .scratch = scratch, .capacity = sizeof(scratch)};
    uint8_t wire[PACKET_PAYLOAD] = {0};
    size_t size = 0;
    snapshot_output_t output = {.bytes = wire, .capacity = sizeof(wire), .written = &size};
    snapshot_tick_t stamp = {.tick = convoy->tick - CONVOY_STARTUP};
    replica_status_t status = replica_send(&convoy->history, output, &queue, stamp);
    if (status != REPLICA_OK)
        return ROVER_ERR_STEP;
    server_payload_t payload = {.bytes = wire, .size = size};
    size_t sent = 0;
    server_status_t result = server_broadcast(&convoy->server, &sent, CONVOY_ROOM, payload);
    return result == SERVER_OK && sent == CONVOY_DRIVERS ? ROVER_OK : ROVER_ERR_STEP;
}

static rover_status_t convoy_advance_car(convoy_driver_t *driver)
{
    assert(driver);
    prediction_command_t command = {0};
    prediction_status_t result = prediction_buffer_take(&driver->commands, &command);
    if (result != PREDICTION_OK)
        return ROVER_ERR_STEP;
    if (driver->commands.synthesized)
        command.user[CONVOY_RESET] = 0;
    convoy_move(&driver->authority, &command, &driver->motion);
    return driver->authority.failed ? ROVER_ERR_STEP : ROVER_OK;
}

static rover_status_t convoy_poll(convoy_t *convoy, convoy_driver_t *driver, size_t side)
{
    assert(convoy && driver && side < CONVOY_ENDS);
    convoy_link_t *link = &driver->link;
    for (size_t i = 0; i < NET_LOOP_PACKETS; i++) {
        net_event_t event = {0};
        net_status_t status = net_poll(link->ends[side], &event);
        if (status == NET_EMPTY)
            return side == CONVOY_CLIENT ? convoy_link_update(link) : ROVER_OK;
        if (status != NET_OK)
            return ROVER_ERR_STEP;
        rover_status_t received = convoy_dispatch(convoy, driver, side, &event);
        if (received != ROVER_OK)
            return received;
    }
    return ROVER_ERR_STEP;
}

static rover_status_t convoy_dispatch(convoy_t *convoy, convoy_driver_t *driver, size_t side,
                                       const net_event_t *event)
{
    assert(convoy && driver && event);
    if (side == CONVOY_HOST)
        return convoy_link_host(&driver->link, &convoy->server, driver, event);
    return convoy_receive(driver, event);
}

static rover_status_t convoy_receive(convoy_driver_t *driver, const net_event_t *event)
{
    assert(driver && event);
    packet_message_t message = {0};
    ROVER_TRY(convoy_link_read(&driver->link, &message, event));
    if (!message.size)
        return ROVER_OK;
    uint8_t work[PACKET_PAYLOAD] = {0};
    snapshot_scratch_t scratch = {.bytes = work, .capacity = sizeof(work)};
    snapshot_view_t frame = {.bytes = message.data, .size = message.size};
    replica_status_t result = replica_receive(&driver->history, scratch, &CONVOY_SCHEMA, frame);
    if (result != REPLICA_OK)
        return ROVER_ERR_STEP;
    uint32_t tick = 0;
    const uint8_t *rows = snapshot_latest(&driver->history, &tick);
    double rtt_ms = (double)client_stats(&driver->link.client).rtt_ms;
    double rtt = rtt_ms * (double)ROVER_SIM_HZ / (double)PACKET_BUDGET_MS;
    result = replica_observe(&driver->clock, tick, rtt);
    if (!rows || result != REPLICA_OK)
        return ROVER_ERR_STEP;
    for (size_t i = 0; i < CONVOY_DRIVERS; i++)
        ROVER_TRY(convoy_record(driver, rows + i * driver->history.layout.stride));
    return ROVER_OK;
}

static rover_status_t convoy_record(convoy_driver_t *driver, const uint8_t *row)
{
    assert(driver && row);
    convoy_car_t car = {0};
    replica_op_t op = REPLICA_SKIP;
    uint32_t id = 0;
    replica_output_t output = {.id = &id, .op = &op, .object = &car};
    snapshot_view_t record = {.bytes = row, .size = driver->history.layout.stride};
    replica_status_t status = replica_read(&CONVOY_SCHEMA, output, record);
    if (status != REPLICA_OK || op != REPLICA_UPDATE || !id || id > CONVOY_DRIVERS)
        return ROVER_ERR_STEP;
    if (id != driver->index + 1)
        return convoy_track(driver, &car);
    uint16_t tick = (uint16_t)driver->clock.latest;
    prediction_status_t result = prediction_reconcile(&driver->prediction, tick, tick, &car);
    return result == PREDICTION_OK && !driver->local.failed ? ROVER_OK : ROVER_ERR_STEP;
}

static replica_pose_t convoy_root(const convoy_car_t *car)
{
    assert(car);
    return (replica_pose_t){
        .position = car->position, .velocity = car->drive.velocity_mps,
        .rotation = quat_from_euler(vec_make(0, car->drive.yaw_rad, 0)), .teleport = car->teleport
    };
}

static rover_status_t convoy_track(convoy_driver_t *driver, const convoy_car_t *car)
{
    assert(driver && car && driver->motion.radius_m > 0);
    replica_pose_t root = convoy_root(car);
    /* Yaw and roll interpolate across whole turns without the pitch pole at a quarter turn. */
    float spin = car->drive.distance_m / driver->motion.radius_m;
    replica_pose_t axle = {
        .rotation = quat_from_euler(vec_make(0, car->drive.steer_rad, spin)),
        .teleport = car->teleport
    };
    double tick = driver->clock.observed;
    if (replica_push(&driver->remote, tick, &root) != REPLICA_OK ||
        replica_push(&driver->axle, tick, &axle) != REPLICA_OK)
        return ROVER_ERR_STEP;
    return ROVER_OK;
}

static rover_status_t convoy_input(convoy_t *convoy, convoy_driver_t *driver)
{
    assert(convoy && driver);
    prediction_command_t command = {.tick = (uint16_t)convoy->tick};
    ROVER_TRY(convoy_command(convoy, &command, driver));
    prediction_status_t pushed = prediction_push(&driver->prediction, command);
    if (pushed != PREDICTION_OK || driver->local.failed)
        return ROVER_ERR_STEP;
    packet_message_t message = {0};
    prediction_output_t output = {.bytes = message.data, .capacity = sizeof(message.data)};
    size_t size = 0;
    prediction_status_t packed = prediction_pack(&driver->prediction, output, &size,
                                                   CONVOY_REDUNDANCY);
    if (packed != PREDICTION_OK)
        return ROVER_ERR_STEP;
    message.size = (uint16_t)size;
    return convoy_link_send(&driver->link, &message);
}

static rover_status_t convoy_command(const convoy_t *convoy, prediction_command_t *out,
                                      const convoy_driver_t *driver)
{
    assert(convoy && out && driver);
    const demo_t *demo = convoy->demo;
    control_vehicle_command_t input = {0};
    if (driver->index != convoy->active) {
        input = convoy_guide(driver, convoy->tick);
    } else if (demo->chase) {
        control_status_t status = control_vehicle_take(demo->host.control, &input);
        if (status != CONTROL_OK)
            return ROVER_ERR_STEP;
    }
    out->buttons = input.parking_brake;
    out->user[CONVOY_RESET] = convoy->reset;
    out->user[CONVOY_BRAKE] = (uint8_t)lroundf(input.brake * (float)UINT8_MAX);
    out->strafe = (int32_t)lroundf(input.steer * (float)PREDICTION_AXIS_MAX);
    out->forward = (int32_t)lroundf(input.throttle * (float)PREDICTION_AXIS_MAX);
    return ROVER_OK;
}

static control_vehicle_command_t convoy_guide(const convoy_driver_t *driver, uint32_t tick)
{
    assert(driver && driver->link.ready);
    size_t point = (tick / CONVOY_SEGMENT) % CONVOY_POINTS;
    float target = quat_euler(driver->link.rotations[point]).y;
    float error = remainderf(driver->local.drive.yaw_rad - target, MAT_PI + MAT_PI);
    float steer = vec_clampf(error / DEMO_TRUCK_DRIVE.steer_limit_rad, -1, 1);
    return (control_vehicle_command_t){.throttle = 1, .steer = steer};
}

static rover_status_t convoy_present(convoy_t *convoy)
{
    assert(convoy && convoy->demo);
    demo_t *demo = convoy->demo;
    for (size_t i = 0; i < CONVOY_DRIVERS; i++) {
        replica_clock_t *clock = &convoy->drivers[i].clock;
        if (!clock->valid)
            continue;
        replica_status_t advanced = replica_advance_clock(clock, 1);
        if (advanced != REPLICA_OK)
            return ROVER_ERR_STEP;
    }
    if (!demo->chase) {
        float step_s = convoy->server.cfg.timestep.step_s;
        control_status_t moved = control_drive(demo->host.control, step_s);
        if (moved != CONTROL_OK)
            return ROVER_ERR_STEP;
    }
    if (!convoy_is_live(convoy))
        return ROVER_OK;
    bool first = !convoy->ghost.count;
    if (first) {
        rover_status_t status = convoy_add_ghost(convoy);
        if (status != ROVER_OK)
            return status;
    }
    return convoy_show(convoy, first);
}

static rover_status_t convoy_show(convoy_t *convoy, bool snap)
{
    assert(convoy_is_live(convoy));
    demo_t *demo = convoy->demo;
    const convoy_driver_t *driver = &convoy->drivers[convoy->active];
    const convoy_car_t *car = &driver->local;
    convoy_pose_t local = {
        .root = convoy_root(car),
        .wheels = {.steer_rad = car->drive.steer_rad, .distance_m = car->drive.distance_m}
    };
    convoy_pose_t remote = {0};
    ROVER_TRY(convoy_sample(driver, &remote));
    ROVER_TRY(convoy_place(demo, &demo->rig, local, snap));
    demo->wheels = local.wheels;
    ROVER_TRY(convoy_place(demo, &convoy->ghost, remote, snap));
    scene_update(demo->host.scene);
    return ROVER_OK;
}

static rover_status_t convoy_sample(const convoy_driver_t *driver, convoy_pose_t *out)
{
    assert(driver && out);
    double tick = driver->clock.estimate;
    replica_pose_t axle = {0};
    if (replica_sample(&driver->remote, &out->root, CONVOY_PLAYBACK, tick) != REPLICA_OK ||
        replica_sample(&driver->axle, &axle, CONVOY_PLAYBACK, tick) != REPLICA_OK)
        return ROVER_ERR_STEP;
    vec3_t angles = quat_euler(axle.rotation);
    out->wheels.steer_rad = angles.y;
    out->wheels.distance_m = angles.z * driver->motion.radius_m;
    return ROVER_OK;
}

static rover_status_t convoy_place(const demo_t *demo, const wheel_rig_t *rig, convoy_pose_t pose,
                                   bool switched)
{
    assert(demo && rig);
    scene_t *scene = demo->host.scene;
    size_t node = NN_NONE;
    if (scene_resolve_ref(scene, &node, rig->anchor) != SCENE_OK)
        return ROVER_ERR_STEP;
    ROVER_TRY(convoy_project(demo, &pose.root.position));
    bool snap = switched || pose.root.teleport;
    if (convoy_set_pose(scene, node, pose.root, snap) != SCENE_OK)
        return ROVER_ERR_STEP;
    wheel_status_t fitted = snap ? wheel_rig_reset(scene, &demo->terrain, rig, pose.wheels) :
                                   wheel_rig_step(scene, &demo->terrain, rig, pose.wheels);
    return fitted == WHEEL_OK ? ROVER_OK : ROVER_ERR_STEP;
}

static scene_status_t convoy_set_pose(scene_t *scene, size_t node, replica_pose_t pose,
                                      bool snap)
{
    assert(scene);
    if (snap) {
        scene_status_t moved = scene_set_position_immediate(scene, node, pose.position);
        if (moved != SCENE_OK)
            return moved;
        return scene_set_rotation_immediate(scene, node, pose.rotation);
    }
    scene_status_t moved = scene_set_position(scene, node, pose.position);
    if (moved != SCENE_OK)
        return moved;
    return scene_set_rotation(scene, node, pose.rotation);
}

static rover_status_t convoy_project(const demo_t *demo, vec3_t *position)
{
    assert(demo && position);
    float height = 0;
    if (terrain_surface_height(&demo->terrain, &height, position->x, position->z) != TERRAIN_OK)
        return ROVER_ERR_STEP;
    const physics_world_t *physics = demo->host.physics;
    position->y = height + physics->bodies[demo->player.body].half_m.y;
    return ROVER_OK;
}

static rover_status_t convoy_measure(convoy_driver_t *driver)
{
    assert(driver);
    convoy_link_measure(&driver->link);
    prediction_status_t status = prediction_sample(&driver->stats, &driver->prediction,
                                                    &driver->commands, 1);
    return status == PREDICTION_OK ? ROVER_OK : ROVER_ERR_STEP;
}
