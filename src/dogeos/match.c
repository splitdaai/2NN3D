/* match.c: one verified session, one WSS connection and one pass per attempt. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "match_internal.h"
#include "nn3d/client.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>

/* Read the trusted page authority, returning its HTTPS port or zero. */
extern int match_web_site(char *host, size_t capacity);
/* Fill a nonce using the browser random source. */
extern void match_web_random(uint64_t *nonce, size_t size);
/* Start or poll same-origin issuance. NULL cancels the current request. */
extern int match_web_pass(const char *name, const char *player, char *out);
#else
#include "desktop_internal.h"
#endif

enum {
    MATCH_HOST_BYTES = 256,
    MATCH_WAIT_MS = 20000,
    MATCH_RETRY_MS = 200,
    MATCH_BYTES_PER_S = 16384,
    MATCH_EVENTS = 32
};

struct dogeos_match {
    dogeos_match_config_t config;
    dogeos_match_phase_t phase;
    uint64_t request;
    uint64_t started;
    net_t *net;
    client_t client;
    bool sent;
#ifdef __EMSCRIPTEN__
    char host[MATCH_HOST_BYTES];
#endif
};

/* Use monotonic time independent of the simulation clock. */
static uint64_t match_now(void);
/* Return zero if no fresh nonce is available. */
static uint64_t match_nonce(void);
/* Cancel pass issuance and drop the carrier without reusing a connection. */
static void match_close(dogeos_match_t *match);
/* Start the transport handshake, rejecting any endpoint without TLS. */
static bool match_open(dogeos_match_t *match, uint64_t request, uint64_t now);
/* Drain a bounded set of events, accepting only the expected server identity. */
static bool match_receive(dogeos_match_t *match, const char *player);
/* Poll the private host and send the result once, after both handshakes. */
static bool match_send(dogeos_match_t *match, const char *player);

dogeos_status_t dogeos_match_create(dogeos_match_t **out, const dogeos_match_config_t *config)
{
    if (!out || !config || !config->session || !match_name(config->match) ||
        !config->connection.secure || config->connection.carrier != NET_WEBSOCKET)
        return DOGEOS_ERR_ARG;
#ifndef __EMSCRIPTEN__
    if (!config->desktop || !config->connection.host || !config->connection.port)
        return DOGEOS_ERR_ARG;
#endif
    dogeos_match_t *match = calloc(1, sizeof(*match));
    if (!match)
        return DOGEOS_UNAVAILABLE;
    match->config = *config;
#ifdef __EMSCRIPTEN__
    int port = match_web_site(match->host, sizeof(match->host));
    if (port <= 0 || port > UINT16_MAX || config->desktop || config->connection.host ||
        config->connection.port) {
        free(match);
        return DOGEOS_ERR_ARG;
    }
    match->config.connection.host = match->host;
    match->config.connection.port = (uint16_t)port;
#endif
    *out = match;
    return DOGEOS_OK;
}

dogeos_match_phase_t dogeos_match_update(dogeos_match_t *match)
{
    if (!match)
        return DOGEOS_MATCH_IDLE;
    dogeos_event_t state = {0};
    dogeos_current(match->config.session, &state);
    if (state.kind != DOGEOS_SIGNED_IN || state.fixture || !match_key(state.text)) {
        match_close(match);
        match->request = 0;
        match->phase = DOGEOS_MATCH_IDLE;
        return match->phase;
    }
    uint64_t now = match_now();
    if (match->request != state.request) {
        match_close(match);
        match->phase = match_open(match, state.request, now) ?
                       DOGEOS_MATCH_CONNECTING : DOGEOS_MATCH_REFUSED;
    }
    bool waiting = match->phase == DOGEOS_MATCH_CONNECTING;
    if (match->phase == DOGEOS_MATCH_REFUSED ||
        (waiting && now - match->started >= MATCH_WAIT_MS) ||
        client_advance(&match->client, now) != CLIENT_OK ||
        !match_receive(match, state.text) || !match_send(match, state.text)) {
        match_close(match);
        match->phase = DOGEOS_MATCH_REFUSED;
    }
    return match->phase;
}

void dogeos_match_destroy(dogeos_match_t *match)
{
    if (match)
        match_close(match);
    free(match);
}

static uint64_t match_now(void)
{
#ifdef __EMSCRIPTEN__
    return (uint64_t)emscripten_get_now();
#else
    return desktop_now();
#endif
}

static uint64_t match_nonce(void)
{
    uint64_t nonce = 0;
#ifdef __EMSCRIPTEN__
    match_web_random(&nonce, sizeof(nonce));
#else
    FILE *random = fopen("/dev/urandom", "rb");
    if (!random)
        return 0;
    if (fread(&nonce, sizeof(nonce), 1, random) != 1)
        nonce = 0;
    fclose(random);
#endif
    return nonce;
}

static void match_close(dogeos_match_t *match)
{
    assert(match);
    if (!match->net)
        return;
#ifdef __EMSCRIPTEN__
    match_web_pass(NULL, NULL, NULL);
#else
    (void)desktop_pass(match->config.desktop, match->request, NULL, NULL);
#endif
    net_destroy(match->net);
    match->net = NULL;
    match->sent = false;
}

static bool match_open(dogeos_match_t *match, uint64_t request, uint64_t now)
{
    assert(match && !match->net && request);
    match->request = request;
    match->started = now;
    if (net_connect(&match->net, &match->config.connection) != NET_OK ||
        !net_is_wss(match->net))
        return false;
    client_cfg_t cfg = {
        .net = match->net, .nonce = match_nonce(),
        .game = {.protocol = DOGEOS_MATCH_PROTOCOL, .version = DOGEOS_MATCH_VERSION},
        .transfer_ms = HANDSHAKE_TIMEOUT_MS, .retry_ms = MATCH_RETRY_MS,
        .bytes_per_s = MATCH_BYTES_PER_S
    };
    return client_init(&match->client, &cfg) == CLIENT_OK;
}

static bool match_receive(dogeos_match_t *match, const char *player)
{
    assert(match && match->net && player);
    for (size_t i = 0; i < MATCH_EVENTS; i++) {
        net_event_t event = {0};
        net_status_t status = net_poll(match->net, &event);
        if (status == NET_EMPTY)
            return true;
        if (status != NET_OK)
            return false;
        packet_message_t message = {0};
        client_status_t result = client_receive(&match->client, &message, &event);
        if (result == CLIENT_IGNORED)
            continue;
        if (result != CLIENT_OK)
            return false;
        if (!message.size)
            continue;
        if (!match->sent || message.size != DOGEOS_PASS_CHARS ||
            memcmp(message.data, player, DOGEOS_PASS_CHARS))
            return false;
        match->phase = DOGEOS_MATCH_JOINED;
    }
    return true;
}

static bool match_send(dogeos_match_t *match, const char *player)
{
    assert(match && match->net && player);
    if (match->sent || client_phase(&match->client) != CLIENT_OPEN)
        return true;
    if (!net_is_wss(match->net))
        return false;
    char pass[DOGEOS_PASS_CHARS + 1] = {0};
#ifdef __EMSCRIPTEN__
    int result = match_web_pass(match->config.match, player, pass);
    if (!result)
        return true;
    bool ready = result > 0;
#else
    dogeos_status_t result = desktop_pass(match->config.desktop, match->request,
                                          match->config.match, pass);
    if (result == DOGEOS_BUSY)
        return true;
    bool ready = result == DOGEOS_OK;
#endif
    delivery_payload_t payload = {(const uint8_t *)pass, DOGEOS_PASS_CHARS};
    match->sent = ready && match_key(pass) && strcmp(pass, player) &&
                  client_send(&match->client, payload) == CLIENT_OK;
    match_clear(pass, sizeof(pass));
    return match->sent;
}
