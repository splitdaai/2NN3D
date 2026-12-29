/* dogeos_gate.c: one nonblocking HTTPS redemption per pending WebSocket session. */
#include <assert.h>
#include <curl/curl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>

#include "match_internal.h"
#include "nn3d/dogeos_gate.h"

enum {
    GATE_URL = 512,
    GATE_BODY = 160,
    GATE_REPLY = 256,
    GATE_HTTP_OK = 200,
    GATE_VERIFY_HOST = 2,
    GATE_TIMEOUT_MS = 5000,
    GATE_WAIT_MS = 15000
};

typedef struct {
    nn_ref_t ref;
    uint64_t since;
    CURL *request;
    size_t size;
    char reply[GATE_REPLY];
    char player[DOGEOS_PASS_CHARS + 1];
    bool failed;
} admission_t;

struct dogeos_gate {
    dogeos_gate_config_t config;
    char url[GATE_URL];
    CURLM *multi;
    struct curl_slist *headers;
    admission_t slots[NET_MAX_PEERS];
};

/* Stage a single POST on the multi handle. The service alone determines identity. */
static bool gate_post(dogeos_gate_t *gate, admission_t *slot, const uint8_t *pass);
/* Configure a fresh TLS request. No redirects or ambient browser credentials. */
static bool gate_configure(CURL *request, const dogeos_gate_t *gate, admission_t *slot);
/* Accumulate one bounded response without copying it to diagnostics. */
static size_t gate_write(char *bytes, size_t size, size_t count, void *context);
/* Accept only a complete, successful response naming one valid player. */
static bool gate_identity(admission_t *slot);
/* Release the outstanding handle before the slot can be reused. */
static void gate_cancel(dogeos_gate_t *gate, admission_t *slot);
/* Drain completed requests without sleeping or waiting for the next one. */
static bool gate_progress(dogeos_gate_t *gate);
/* Check the generation again before publishing a result to the peer. */
static void gate_finish(dogeos_gate_t *gate, CURLMsg *done);
/* Refuse only the affected sessions. Kicking synchronously emits SERVER_LEAVE. */
static void gate_tick(dogeos_gate_t *gate);

dogeos_status_t dogeos_gate_create(dogeos_gate_t **out, const dogeos_gate_config_t *config)
{
    if (!out || !config || !config->server || !config->listener || !match_name(config->match) ||
        !match_key(config->secret) || !config->origin)
        return DOGEOS_ERR_ARG;
    const char prefix[] = "https://";
    const char *origin = config->origin;
    if (strncmp(origin, prefix, sizeof(prefix) - 1) || !origin[sizeof(prefix) - 1] ||
        strpbrk(origin + sizeof(prefix) - 1, "/\\?#@% \r\n\t"))
        return DOGEOS_ERR_ARG;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return DOGEOS_UNAVAILABLE;
    dogeos_gate_t *gate = calloc(1, sizeof(*gate));
    if (!gate) {
        curl_global_cleanup();
        return DOGEOS_UNAVAILABLE;
    }
    gate->config = *config;
    int n = snprintf(gate->url, sizeof(gate->url), "%s/auth/match/redeem", origin);
    gate->multi = curl_multi_init();
    gate->headers = curl_slist_append(NULL, "Content-Type: application/json");
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    if (n < 0 || (size_t)n >= sizeof(gate->url) || !gate->multi || !gate->headers ||
        !info || !(info->features & CURL_VERSION_ASYNCHDNS)) {
        dogeos_gate_destroy(gate);
        return DOGEOS_UNAVAILABLE;
    }
    *out = gate;
    return DOGEOS_OK;
}

void dogeos_gate_destroy(dogeos_gate_t *gate)
{
    if (!gate)
        return;
    for (size_t i = 0; i < NET_MAX_PEERS; i++)
        gate_cancel(gate, &gate->slots[i]);
    if (gate->multi)
        (void)curl_multi_cleanup(gate->multi);
    curl_slist_free_all(gate->headers);
    free(gate);
    curl_global_cleanup();
}

const char *dogeos_gate_player(const dogeos_gate_t *gate, nn_ref_t ref)
{
    server_client_t live = {0};
    if (!gate || server_resolve(gate->config.server, &live, ref) != SERVER_OK)
        return NULL;
    const admission_t *slot = &gate->slots[ref.slot];
    if (slot->ref.generation != ref.generation || slot->failed || !slot->player[0])
        return NULL;
    return slot->player;
}

void dogeos_gate_event(dogeos_gate_t *gate, const server_event_t *event)
{
    if (!gate || !event)
        return;
    if (event->kind == SERVER_TICK) {
        gate_tick(gate);
        return;
    }
    nn_ref_t ref = event->client.ref;
    if (ref.slot >= NET_MAX_PEERS || !ref.generation)
        return;
    admission_t *slot = &gate->slots[ref.slot];
    if (event->kind == SERVER_JOIN) {
        gate_cancel(gate, slot);
        *slot = (admission_t){.ref = ref, .since = (uint64_t)gate->config.server->elapsed_ms,
                             .failed = event->client.source.endpoint != gate->config.listener};
        return;
    }
    if (ref.generation != slot->ref.generation)
        return;
    if (event->kind == SERVER_LEAVE) {
        gate_cancel(gate, slot);
        *slot = (admission_t){0};
    } else if (event->kind == SERVER_MESSAGE && !slot->player[0] && !slot->failed) {
        slot->failed = slot->request || event->size != DOGEOS_PASS_CHARS ||
                       !gate_post(gate, slot, event->bytes);
    }
}

static bool gate_post(dogeos_gate_t *gate, admission_t *slot, const uint8_t *pass)
{
    assert(gate && slot && !slot->request && pass);
    char text[DOGEOS_PASS_CHARS + 1] = {0};
    memcpy(text, pass, DOGEOS_PASS_CHARS);
    if (!match_key(text)) {
        match_clear(text, sizeof(text));
        return false;
    }
    char body[GATE_BODY];
    int n = snprintf(body, sizeof(body), "{\"match\":\"%s\",\"pass\":\"%s\"}",
                     gate->config.match, text);
    match_clear(text, sizeof(text));
    CURL *request = curl_easy_init();
    bool ready = request && n > 0 && (size_t)n < sizeof(body) &&
                 gate_configure(request, gate, slot) &&
                 curl_easy_setopt(request, CURLOPT_COPYPOSTFIELDS, body) == CURLE_OK &&
                 curl_multi_add_handle(gate->multi, request) == CURLM_OK;
    match_clear(body, sizeof(body));
    if (!ready) {
        if (request)
            curl_easy_cleanup(request);
        return false;
    }
    slot->request = request;
    return true;
}

static bool gate_configure(CURL *request, const dogeos_gate_t *gate, admission_t *slot)
{
    assert(request && gate && slot);
    const char *ca = gate->config.ca_file;
    if (ca && curl_easy_setopt(request, CURLOPT_CAINFO, ca) != CURLE_OK)
        return false;
    return curl_easy_setopt(request, CURLOPT_URL, gate->url) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, "https") == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2) ==
               CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_SSL_VERIFYHOST, (long)GATE_VERIFY_HOST) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_QUICK_EXIT, 1L) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, (long)GATE_TIMEOUT_MS) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_HTTPHEADER, gate->headers) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_HTTPAUTH, (long)CURLAUTH_BEARER) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_XOAUTH2_BEARER, gate->config.secret) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, gate_write) == CURLE_OK &&
           curl_easy_setopt(request, CURLOPT_WRITEDATA, slot) == CURLE_OK;
}

static size_t gate_write(char *bytes, size_t size, size_t count, void *context)
{
    admission_t *slot = context;
    assert(bytes && slot && slot->size < GATE_REPLY);
    if (!size || count > (GATE_REPLY - 1 - slot->size) / size)
        return 0;
    size_t length = size * count;
    memcpy(slot->reply + slot->size, bytes, length);
    slot->size += length;
    return length;
}

static bool gate_identity(admission_t *slot)
{
    assert(slot && slot->request);
    long status = 0;
    if (curl_easy_getinfo(slot->request, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK ||
        status != GATE_HTTP_OK || !slot->size || memchr(slot->reply, 0, slot->size))
        return false;
    json_tokener *parser = json_tokener_new();
    if (!parser)
        return false;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    json_object *data = json_tokener_parse_ex(parser, slot->reply, (int)slot->size);
    json_object *id = NULL;
    bool valid = data && json_tokener_get_parse_end(parser) == slot->size &&
                 json_object_object_get_ex(data, "playerId", &id) &&
                 json_object_is_type(id, json_type_string) &&
                 json_object_get_string_len(id) == DOGEOS_PASS_CHARS &&
                 match_key(json_object_get_string(id));
    if (valid)
        memcpy(slot->player, json_object_get_string(id), sizeof(slot->player));
    json_object_put(data);
    json_tokener_free(parser);
    return valid;
}

static void gate_cancel(dogeos_gate_t *gate, admission_t *slot)
{
    assert(gate && slot);
    if (!slot->request)
        return;
    (void)curl_multi_remove_handle(gate->multi, slot->request);
    curl_easy_cleanup(slot->request);
    slot->request = NULL;
}

static bool gate_progress(dogeos_gate_t *gate)
{
    assert(gate && gate->multi);
    int running = 0;
    if (curl_multi_perform(gate->multi, &running) != CURLM_OK)
        return false;
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        int remaining = 0;
        CURLMsg *done = curl_multi_info_read(gate->multi, &remaining);
        if (!done)
            break;
        gate_finish(gate, done);
    }
    return true;
}

static void gate_finish(dogeos_gate_t *gate, CURLMsg *done)
{
    assert(gate && done && done->msg == CURLMSG_DONE);
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        admission_t *slot = &gate->slots[i];
        if (slot->request != done->easy_handle)
            continue;
        server_client_t live = {0};
        server_t *server = gate->config.server;
        bool valid = !slot->failed && done->data.result == CURLE_OK &&
                     server_resolve(server, &live, slot->ref) == SERVER_OK &&
                     live.source.endpoint == gate->config.listener && gate_identity(slot);
        gate_cancel(gate, slot);
        const char *player = valid ? dogeos_gate_player(gate, slot->ref) : NULL;
        server_payload_t ack = {(const uint8_t *)player, DOGEOS_PASS_CHARS};
        slot->failed = !player || server_send(server, slot->ref, ack) != SERVER_OK;
        return;
    }
}

static void gate_tick(dogeos_gate_t *gate)
{
    assert(gate && gate->config.server);
    bool ready = gate_progress(gate);
    server_t *server = gate->config.server;
    uint64_t now = (uint64_t)server->elapsed_ms;
    for (size_t i = 0; i < NET_MAX_PEERS; i++) {
        admission_t *slot = &gate->slots[i];
        if (!slot->ref.generation || (slot->player[0] && !slot->failed))
            continue;
        if (ready && !slot->failed && now - slot->since < GATE_WAIT_MS)
            continue;
        static const uint8_t denied = 0;
        (void)server_kick(server, slot->ref, (server_payload_t){&denied, 1});
    }
}
