/* server_run.c: fair bounded carrier polling and fixed-step server scheduling. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>

#include "nn3d/server_main.h"

static const double SERVER_RUN_NS_PER_SECOND = 1.0e9;

typedef struct {
    server_t *server;
    const server_app_t *app;
    server_time_t time;
    server_stats_t *stats;
    size_t next;
    server_status_t status;
    uint64_t start;
} server_run_t;

typedef struct {
    uint64_t id;
    size_t count;
} server_run_peer_t;

typedef struct {
    server_run_peer_t peers[SERVER_CARRIERS][NET_MAX_PEERS];
    size_t idle;
} server_run_batch_t;

/* Validate borrowed configuration, including the representable sleep range. */
static bool server_run_is_valid(const server_app_t *app, server_time_t time);
/* Advance the fixed clock until stop. Propagate clock, sleep or polling errors. */
static server_status_t server_run_drive(server_run_t *run);
/* Subtract work time before sleeping or advancing the clock. */
static server_status_t server_run_frame(server_run_t *run, uint64_t *last);
/* Start the timer before polling. The context is a live runner. */
static server_status_t server_run_before_tick(void *context);
/* Alternate carriers until both are idle or the tick budget runs out. */
static server_status_t server_run_drain(server_run_t *run);
/* Consume one poll. Only an empty carrier advances the idle count. */
static server_status_t server_run_poll(server_run_t *run, server_run_batch_t *batch,
                                        net_t *endpoint, size_t carrier);
/* Charge one datagram to a bounded per-carrier table. */
static bool server_run_charge(server_run_peer_t *peers, net_peer_t peer, size_t budget);
/* Forward a borrowed event. Refuse full joins before any game payload. */
static server_status_t server_run_receive(server_run_t *run, net_t *endpoint,
                                           const net_event_t *event);
/* Relay a borrowed session event through the application's static hooks. */
static void server_run_dispatch(void *context, const server_event_t *event);
/* Report tick overruns, recording a failed clock for the outer loop. */
static void server_run_measure(server_run_t *run);
/* Release active sessions before the borrowed runner context goes away. */
static void server_run_shutdown(server_run_t *run);
/* Write one diagnostic tagged with the current simulation step. */
static void server_run_report(const server_run_t *run, const char *level, const char *message);

server_status_t server_run(const server_app_t *app, server_stats_t *out, server_time_t time)
{
    static const server_hooks_t hooks = {
        .event = server_run_dispatch, .poll_tick = server_run_before_tick
    };
    if (!out || !server_run_is_valid(app, time))
        return SERVER_ERR_ARG;
    *out = (server_stats_t){0};
    server_t local = {0};
    server_run_t run = {.app = app, .time = time, .stats = out,
                        .server = app->sessions ? app->sessions : &local};
    server_cfg_t cfg = app->cfg;
    cfg.context = &run;
    cfg.hooks = &hooks;
    server_status_t status = server_init(run.server, cfg);
    if (status != SERVER_OK)
        return status;
    server_run_report(&run, "info", "started");
    status = server_run_drive(&run);
    server_run_shutdown(&run);
    if (status == SERVER_OK)
        server_run_report(&run, "info", "stopped");
    else
        server_run_report(&run, "error", "host failure");
    return status;
}

static bool server_run_is_valid(const server_app_t *app, server_time_t time)
{
    const server_time_hooks_t *clock = time.hooks;
    if (!app || !clock || !clock->now || !clock->sleep || !clock->stop || !app->poll_budget)
        return false;
    const server_hooks_t *hooks = app->cfg.hooks;
    if (!hooks || !hooks->event || hooks->poll_tick || (app->routes && !app->routes->room))
        return false;
    if (app->full.size > NET_DATAGRAM_BYTES || (app->full.size && !app->full.bytes))
        return false;
    double step = (double)app->cfg.timestep.step_s;
    return step <= (double)UINT32_MAX && step >= 1.0 / SERVER_RUN_NS_PER_SECOND;
}

static server_status_t server_run_drive(server_run_t *run)
{
    assert(run && run->time.hooks);
    const server_time_hooks_t *clock = run->time.hooks;
    uint64_t last = 0;
    server_status_t status = clock->now(run->time.context, &last);
    /* Intentionally nonterminating scheduler until stop or host failure. */
    while (status == SERVER_OK && !clock->stop(run->time.context))
        status = server_run_frame(run, &last);
    return status;
}

static server_status_t server_run_frame(server_run_t *run, uint64_t *last)
{
    assert(run && last);
    const server_time_hooks_t *clock = run->time.hooks;
    uint64_t now = 0;
    server_status_t status = clock->now(run->time.context, &now);
    if (status != SERVER_OK)
        return status;
    if (now < *last)
        return SERVER_ERR_CLOCK;
    server_t *server = run->server;
    double remaining = (double)server->clock.cfg.step_s - server->clock.accumulator_s;
    double elapsed = (double)(now - *last) / SERVER_RUN_NS_PER_SECOND;
    if (elapsed < remaining) {
        uint64_t delay = (uint64_t)ceil((remaining - elapsed) * SERVER_RUN_NS_PER_SECOND);
        return clock->sleep(run->time.context, delay);
    }
    *last = now;
    status = server_advance(server, (float)elapsed);
    return status == SERVER_OK ? run->status : status;
}

static server_status_t server_run_before_tick(void *context)
{
    server_run_t *run = context;
    assert(run && run->time.hooks);
    const server_time_hooks_t *clock = run->time.hooks;
    if (run->status != SERVER_OK || clock->stop(run->time.context))
        return run->status;
    server_status_t status = clock->now(run->time.context, &run->start);
    if (status != SERVER_OK)
        return status;
    return server_run_drain(run);
}

static server_status_t server_run_drain(server_run_t *run)
{
    assert(run && run->next < SERVER_CARRIERS);
    const server_app_t *app = run->app;
    net_t *ends[SERVER_CARRIERS] = {app->udp, app->websocket};
    server_run_batch_t batch = {0};
    size_t left = app->poll_budget;
    /* Each pass consumes a poll or visits a missing carrier, which counts as idle. */
    while (left && batch.idle < SERVER_CARRIERS) {
        size_t carrier = run->next;
        run->next = (carrier + 1) % SERVER_CARRIERS;
        batch.idle++;
        if (!ends[carrier])
            continue;
        left--;
        server_status_t status = server_run_poll(run, &batch, ends[carrier], carrier);
        if (status != SERVER_OK)
            return status;
    }
    return SERVER_OK;
}

static server_status_t server_run_poll(server_run_t *run, server_run_batch_t *batch,
                                        net_t *endpoint, size_t carrier)
{
    assert(run && batch && endpoint && carrier < SERVER_CARRIERS);
    const server_app_t *app = run->app;
    server_stats_t *stats = run->stats;
    stats->polls++;
    net_event_t event = {0};
    net_status_t polled = net_poll(endpoint, &event);
    if (polled == NET_EMPTY)
        return SERVER_OK;
    batch->idle = 0;
    if (polled == NET_AGAIN) {
        stats->yields++;
        return SERVER_OK;
    }
    if (polled != NET_OK)
        return SERVER_ERR_POLL;
    if (event.kind == NET_DATAGRAM) {
        bool allowed = server_run_charge(batch->peers[carrier], event.peer, app->peer_budget);
        if (!allowed) {
            stats->limited++;
            return SERVER_OK;
        }
    }
    return server_run_receive(run, endpoint, &event);
}

static bool server_run_charge(server_run_peer_t *peers, net_peer_t peer, size_t budget)
{
    assert(peers && peer.id);
    if (!budget)
        return true;
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        server_run_peer_t *item = &peers[i];
        if (item->id && item->id != peer.id)
            continue;
        if (item->count >= budget)
            return false;
        item->id = peer.id;
        item->count++;
        return true;
    }
    return false;
}

static server_status_t server_run_receive(server_run_t *run, net_t *endpoint,
                                           const net_event_t *event)
{
    assert(run && endpoint && event);
    const server_app_t *app = run->app;
    const server_routes_t *routes = app->routes;
    server_source_t source = {.endpoint = endpoint};
    if (event->kind == NET_CONNECTED && routes)
        source.room = routes->room(app->cfg.context, endpoint, event->peer);
    server_status_t status = server_receive(run->server, source, event);
    server_stats_t *stats = run->stats;
    if (status == SERVER_FULL) {
        stats->refused++;
        if (app->full.size)
            (void)net_send(endpoint, event->peer, app->full.bytes, app->full.size);
        (void)net_disconnect(endpoint, event->peer);
        return SERVER_OK;
    }
    if (status == SERVER_LIMIT)
        stats->limited++;
    /* One peer's route fault, lost reply or stale event must not stop unrelated rooms. */
    if (status == SERVER_ERR_SEND || status == SERVER_ERR_PEER || status == SERVER_ERR_DELIVERY ||
        status == SERVER_IGNORED || status == SERVER_LIMIT)
        return SERVER_OK;
    return status;
}

static void server_run_dispatch(void *context, const server_event_t *event)
{
    server_run_t *run = context;
    assert(run && event);
    const server_app_t *app = run->app;
    const server_hooks_t *hooks = app->cfg.hooks;
    const server_time_hooks_t *clock = run->time.hooks;
    if (event->kind == SERVER_TICK && clock->stop(run->time.context))
        return;
    hooks->event(app->cfg.context, event);
    if (event->timed_out)
        (void)net_disconnect(event->client.source.endpoint, event->client.peer);
    if (event->kind == SERVER_TICK)
        server_run_measure(run);
}

static void server_run_measure(server_run_t *run)
{
    assert(run && run->stats);
    server_stats_t *stats = run->stats;
    stats->ticks++;
    const server_time_hooks_t *clock = run->time.hooks;
    uint64_t end = 0;
    run->status = clock->now(run->time.context, &end);
    if (run->status != SERVER_OK)
        return;
    if (end < run->start) {
        run->status = SERVER_ERR_CLOCK;
        return;
    }
    uint64_t duration = end - run->start;
    if (duration > stats->worst_tick_ns)
        stats->worst_tick_ns = duration;
    const server_app_t *app = run->app;
    if ((double)duration > (double)app->cfg.timestep.step_s * SERVER_RUN_NS_PER_SECOND) {
        stats->slow_ticks++;
        server_run_report(run, "warn", "tick exceeded interval");
    }
}

static void server_run_shutdown(server_run_t *run)
{
    assert(run && run->server);
    server_t *server = run->server;
    for (size_t i = 0; i < server->cfg.capacity; i++) {
        nn_ref_t ref = server->slots[i].client.ref;
        if (ref.generation)
            (void)server_leave(server, ref);
    }
    const server_app_t *app = run->app;
    server->cfg = app->cfg;
    server_stats_t *stats = run->stats;
    stats->dropped_frames = server->overruns;
}

static void server_run_report(const server_run_t *run, const char *level, const char *message)
{
    const server_t *server = run->server;
    fprintf(stderr, "[%s] tick=%" PRIu64 " %s\n", level, server->tick, message);
}
