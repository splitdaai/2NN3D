/* match_server.c: a private match listener for a same-host WSS reverse proxy. */
#include <assert.h>
#include <inttypes.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/dogeos_gate.h"
#include "nn3d/server_main.h"

enum {
    MATCH_HZ = 60,
    MATCH_STEPS = 5,
    MATCH_POLLS = 128,
    MATCH_PEER_POLLS = 8,
    MATCH_COOKIE_BYTES = 32,
    MATCH_DECIMAL = 10
};
static const float MATCH_FRAME = 0.25f;

typedef struct {
    server_t server;
    dogeos_gate_t *gate;
    const char *origin;
    unsigned char key[MATCH_COOKIE_BYTES];
} match_server_t;

/* Listen only on loopback. An omitted port requests an ephemeral one. */
static bool match_listen(server_app_t *app, match_server_t *state);
/* Authenticate each reachability challenge with an independent per-process key. */
static uint64_t match_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued);
/* The admission gate owns all traffic on this membership-only server. */
static void match_event(void *context, const server_event_t *event);

server_status_t server_app_init(server_app_t *app, int argc, char **argv)
{
    static const server_hooks_t hooks = {.event = match_event};
    if (!app || !argv || argc != 1)
        return SERVER_ERR_ARG;
    match_server_t *state = calloc(1, sizeof(*state));
    if (!state)
        return SERVER_ERR_SETUP;
    state->origin = getenv("AUTH_ORIGIN");
    *app = (server_app_t){
        .sessions = &state->server, .peer_budget = MATCH_PEER_POLLS, .poll_budget = MATCH_POLLS,
        .cfg = {
            .capacity = NET_MAX_PEERS, .messages_per_client = 1,
            .messages_per_tick = NET_MAX_PEERS, .hooks = &hooks, .context = state,
            .admission = {.game = {.protocol = DOGEOS_MATCH_PROTOCOL,
                                   .version = DOGEOS_MATCH_VERSION},
                          .cookie = match_cookie, .context = state},
            .timestep = {.step_s = 1.0f / (float)MATCH_HZ, .max_frame_s = MATCH_FRAME,
                         .max_steps = MATCH_STEPS}
        }
    };
    if (!state->origin || RAND_bytes(state->key, MATCH_COOKIE_BYTES) != 1 ||
        !match_listen(app, state)) {
        server_app_deinit(app, &(server_stats_t){0});
        return SERVER_ERR_SETUP;
    }
    return SERVER_OK;
}

void server_app_deinit(server_app_t *app, const server_stats_t *stats)
{
    assert(app && app->cfg.context && stats);
    (void)stats;
    match_server_t *state = app->cfg.context;
    dogeos_gate_destroy(state->gate);
    net_destroy(app->websocket);
    OPENSSL_cleanse(state->key, sizeof(state->key));
    free(state);
    *app = (server_app_t){0};
}

static bool match_listen(server_app_t *app, match_server_t *state)
{
    assert(app && state);
    const char *port = getenv("MATCH_PORT");
    char *end = NULL;
    unsigned long number = port ? strtoul(port, &end, MATCH_DECIMAL) : 0;
    if (port && (!*port || *end || number > UINT16_MAX))
        return false;
    net_config_t ws = {
        .carrier = NET_WEBSOCKET, .host = "127.0.0.1", .port = (uint16_t)number,
        .origins = &state->origin, .origin_count = 1, .max_peers_per_address = NET_MAX_PEERS
    };
    uint16_t bound = 0;
    if (net_listen(&app->websocket, &bound, &ws) != NET_OK)
        return false;
    dogeos_gate_config_t config = {
        .server = app->sessions, .listener = app->websocket, .origin = state->origin,
        .match = getenv("MATCH_ID"), .secret = getenv("MATCH_KEY"),
        .ca_file = getenv("MATCH_CA_FILE")
    };
    if (dogeos_gate_create(&state->gate, &config) != DOGEOS_OK)
        return false;
    printf("%" PRIu16 "\n", bound);
    fflush(stdout);
    return true;
}

static uint64_t match_cookie(void *context, net_peer_t peer, uint64_t nonce, uint64_t issued)
{
    match_server_t *state = context;
    assert(state);
    const uint64_t challenge[] = {peer.id, nonce, issued};
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    uint64_t cookie = 0;
    if (!HMAC(EVP_sha256(), state->key, MATCH_COOKIE_BYTES, (const unsigned char *)challenge,
              sizeof(challenge), digest, &length) || length < sizeof(cookie))
        abort();
    memcpy(&cookie, digest, sizeof(cookie));
    return cookie;
}

static void match_event(void *context, const server_event_t *event)
{
    match_server_t *state = context;
    assert(state && event);
    dogeos_gate_event(state->gate, event);
}
