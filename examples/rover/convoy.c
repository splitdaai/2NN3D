/* convoy.c: two predicted drivers sharing a fixed-tick room on the practice course. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "convoy.h"
#include "convoy_link.h"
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
    CONVOY_ROOM = 0,
    CONVOY_ROW_HEIGHT = 22,
    CONVOY_PERCENT = 100,
    CONVOY_BYTES = PACKET_PAYLOAD * SNAPSHOT_HISTORY
};
static const float CONVOY_SPEED = 4.0f;
static const float CONVOY_LIMIT = 30;
static const float CONVOY_SEPARATION = 3;
static const double CONVOY_THRESHOLD = 0.015;
static const replica_playback_t CONVOY_PLAYBACK = {
    .ticks_per_second = ROVER_SIM_HZ, .delay_ticks = 6, .extrapolation_ticks = 2
};

typedef struct {
    float step_s;
    vec3_t spawn;
} convoy_motion_t;

/* Each driver predicts its own state and buffers only the other car for presentation. */
typedef struct {
    convoy_link_t link;
    convoy_motion_t motion;
    prediction_t prediction;
    prediction_buffer_t commands;
    prediction_stats_t stats;
    replica_pose_t local;
    replica_pose_t authority;
    replica_track_t remote;
    replica_clock_t clock;
    snapshot_t history;
    uint8_t storage[CONVOY_BYTES];
    size_t index;
} convoy_driver_t;

struct convoy {
    demo_t *demo;
    size_t ghost;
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
/* Add the initially hidden remote car to a borrowed scene. */
static rover_status_t convoy_add_ghost(convoy_t *convoy);
/* Initialize one driver with disjoint receive history. */
static rover_status_t convoy_driver_init(convoy_driver_t *driver, snapshot_layout_t layout);
/* Reproducible test cookie for in-process peers only. Never use on a public listener. */
static uint64_t convoy_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued);
/* Advance one bounded planar state identically on client and host. */
static void convoy_move(void *state, const prediction_command_t *command, const void *context);
/* Compare positions without assuming alignment of saved bytes. */
static double convoy_error(const uint8_t *saved, const void *authority, const void *context);
/* Route borrowed server events, latching failures for the fixed-step caller. */
static void convoy_event(void *context, const server_event_t *event);
/* Simulate the next authority tick after initial buffering. */
static rover_status_t convoy_publish(convoy_t *convoy);
/* Drain one endpoint, bounded by the loopback queue capacity. */
static rover_status_t convoy_poll(convoy_t *convoy, convoy_driver_t *driver, size_t side);
/* Route one event to its receiving endpoint. */
static rover_status_t convoy_dispatch(convoy_t *convoy, convoy_driver_t *driver, size_t side,
                                       const net_event_t *event);
/* Decode a borrowed room snapshot into the driver's private histories. */
static rover_status_t convoy_receive(convoy_driver_t *driver, const net_event_t *event);
/* Reconcile a local row or append a delayed remote pose. */
static rover_status_t convoy_record(convoy_driver_t *driver, const uint8_t *row);
/* Send one predicted command plus recent inputs for loss recovery. */
static rover_status_t convoy_input(convoy_t *convoy, convoy_driver_t *driver);
/* Select manual steering or the reliable autopilot guide. */
static rover_status_t convoy_command(const convoy_t *convoy, prediction_command_t *out,
                                      const convoy_driver_t *driver);
/* Present the selected driver's predicted state and the other driver's delayed replica. */
static rover_status_t convoy_present(convoy_t *convoy);
/* Sample both cars without advancing either clock. A seat switch replaces both endpoints. */
static rover_status_t convoy_show(const convoy_t *convoy, bool switched);
/* Project onto the terrain. Replace both endpoints on a seat change or teleport. */
static rover_status_t convoy_place(const demo_t *demo, size_t node, replica_pose_t pose,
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
    if (!demo || !demo->host.scene || !(step_s > 0))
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
    replica_status_t result = replica_layout(&REPLICA_POSE, &layout, PACKET_PAYLOAD,
                                               CONVOY_DRIVERS);
    if (result != REPLICA_OK)
        return ROVER_ERR_BOOT;
    snapshot_status_t history = snapshot_init(&convoy->history, layout, convoy->storage,
                                               sizeof(convoy->storage));
    if (history != SNAPSHOT_OK)
        return ROVER_ERR_BOOT;
    demo_t *demo = convoy->demo;
    for (size_t i = 0; i < CONVOY_DRIVERS; i++) {
        convoy_driver_t *driver = &convoy->drivers[i];
        driver->index = i;
        driver->motion = (convoy_motion_t){.step_s = step_s, .spawn = demo->player.spawn};
        driver->motion.spawn.x += (float)i * CONVOY_SEPARATION;
        driver->link.game = cfg.admission.game;
        rover_status_t status = convoy_driver_init(driver, layout);
        if (status != ROVER_OK)
            return status;
    }
    return convoy_add_ghost(convoy);
}

static rover_status_t convoy_add_ghost(convoy_t *convoy)
{
    assert(convoy && convoy->demo);
    demo_t *demo = convoy->demo;
    scene_t *scene = demo->host.scene;
    scene_status_t added = scene_add(scene, &convoy->ghost, NN_NONE);
    if (added != SCENE_OK)
        return ROVER_ERR_BOOT;
    added = scene_set_drawable(scene, convoy->ghost, demo->rover_mesh, demo->rover_tex);
    if (added != SCENE_OK)
        return ROVER_ERR_BOOT;
    return scene_set_visible(scene, convoy->ghost, false) == SCENE_OK ? ROVER_OK : ROVER_ERR_BOOT;
}

static rover_status_t convoy_driver_init(convoy_driver_t *driver, snapshot_layout_t layout)
{
    assert(driver && driver->index < CONVOY_DRIVERS);
    driver->local = (replica_pose_t){.position = driver->motion.spawn, .rotation = quat_identity()};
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
    replica_pose_t *pose = state;
    const convoy_motion_t *motion = context;
    float scale = CONVOY_SPEED / (float)PREDICTION_AXIS_MAX;
    pose->velocity = vec_make((float)command->strafe * scale, 0, (float)command->forward * scale);
    vec3_t position = vec_add(pose->position, vec_scale(pose->velocity, motion->step_s));
    position.x = vec_clampf(position.x, -CONVOY_LIMIT, CONVOY_LIMIT);
    position.z = vec_clampf(position.z, -CONVOY_LIMIT, CONVOY_LIMIT);
    pose->teleport = command->buttons != 0;
    pose->position = pose->teleport ? motion->spawn : position;
    float yaw = (float)command->yaw * CONVOY_PI / (float)INT16_MAX;
    pose->rotation = quat_from_euler(vec_make(0, yaw, 0));
}

static double convoy_error(const uint8_t *saved, const void *authority, const void *context)
{
    (void)context;
    replica_pose_t prior = {0};
    memcpy(&prior, saved, sizeof(prior));
    const replica_pose_t *actual = authority;
    return vec_length(vec_sub(prior.position, actual->position));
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
        prediction_command_t command = {0};
        prediction_status_t result = prediction_buffer_take(&driver->commands, &command);
        if (result != PREDICTION_OK)
            return ROVER_ERR_STEP;
        convoy_move(&driver->authority, &command, &driver->motion);
        items[i] = (replica_item_t){.id = i + 1, .op = REPLICA_UPDATE,
                                    .object = &driver->authority};
    }
    uint8_t scratch[PACKET_PAYLOAD] = {0};
    replica_queue_t queue = {.items = items, .count = CONVOY_DRIVERS, .schema = &REPLICA_POSE,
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
    replica_status_t result = replica_receive(&driver->history, scratch, &REPLICA_POSE, frame);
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
    replica_pose_t pose = {0};
    replica_op_t op = REPLICA_SKIP;
    uint32_t id = 0;
    replica_output_t output = {.id = &id, .op = &op, .object = &pose};
    snapshot_view_t record = {.bytes = row, .size = driver->history.layout.stride};
    replica_status_t status = replica_read(&REPLICA_POSE, output, record);
    if (status != REPLICA_OK || op != REPLICA_UPDATE || !id || id > CONVOY_DRIVERS)
        return ROVER_ERR_STEP;
    if (id == driver->index + 1) {
        uint16_t tick = (uint16_t)driver->clock.latest;
        prediction_status_t result = prediction_reconcile(&driver->prediction, tick, tick, &pose);
        return result == PREDICTION_OK ? ROVER_OK : ROVER_ERR_STEP;
    }
    status = replica_push(&driver->remote, driver->clock.observed, &pose);
    return status == REPLICA_OK ? ROVER_OK : ROVER_ERR_STEP;
}

static rover_status_t convoy_input(convoy_t *convoy, convoy_driver_t *driver)
{
    assert(convoy && driver);
    prediction_command_t command = {.tick = (uint16_t)convoy->tick};
    ROVER_TRY(convoy_command(convoy, &command, driver));
    prediction_status_t pushed = prediction_push(&driver->prediction, command);
    if (pushed != PREDICTION_OK)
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
    const input_t *in = demo->host.input;
    size_t point = (convoy->tick / CONVOY_SEGMENT) % CONVOY_POINTS;
    vec3_t direction = driver->link.directions[point];
    vec3_t angles = quat_euler(driver->link.rotations[point]);
    if (driver->index == convoy->active) {
        scene_status_t status = scene_euler(demo->host.scene, &angles, demo->player.node);
        if (status != SCENE_OK)
            return ROVER_ERR_STEP;
        vec3_t forward = mat_forward(quat_matrix(quat_from_euler(angles)));
        direction = control_wish_dir(forward, input_axis(in, DEMO_ACTION_FORWARD),
                                     input_axis(in, DEMO_ACTION_STRAFE));
        if (!demo->chase)
            direction = vec_zero();
    }
    out->buttons = convoy->reset;
    out->yaw = (int16_t)lroundf(angles.y / CONVOY_PI * (float)INT16_MAX);
    out->strafe = (int32_t)lroundf(direction.x * (float)PREDICTION_AXIS_MAX);
    out->forward = (int32_t)lroundf(direction.z * (float)PREDICTION_AXIS_MAX);
    return ROVER_OK;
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
    return convoy_show(convoy, false);
}

static rover_status_t convoy_show(const convoy_t *convoy, bool switched)
{
    assert(convoy_is_live(convoy));
    const demo_t *demo = convoy->demo;
    const convoy_driver_t *driver = &convoy->drivers[convoy->active];
    replica_pose_t remote = {0};
    replica_status_t status = replica_sample(&driver->remote, &remote, CONVOY_PLAYBACK,
                                             driver->clock.estimate);
    if (status != REPLICA_OK)
        return ROVER_ERR_STEP;
    ROVER_TRY(convoy_place(demo, demo->player.node, driver->local, switched));
    ROVER_TRY(convoy_place(demo, convoy->ghost, remote, switched));
    scene_t *scene = demo->host.scene;
    scene_status_t shown = scene_set_visible(scene, convoy->ghost, true);
    scene_update(scene);
    return shown == SCENE_OK ? ROVER_OK : ROVER_ERR_STEP;
}

static rover_status_t convoy_place(const demo_t *demo, size_t node, replica_pose_t pose,
                                   bool switched)
{
    assert(demo);
    scene_t *scene = demo->host.scene;
    ROVER_TRY(convoy_project(demo, &pose.position));
    const bool snap = switched || pose.teleport;
    scene_status_t placed = convoy_set_pose(scene, node, pose, snap);
    return placed == SCENE_OK ? ROVER_OK : ROVER_ERR_STEP;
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
    position->y = height + physics->bodies[demo->player.body].radius_m;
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
