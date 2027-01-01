/* desktop.c: the worker retains both credentials. Only the WSS client gets a pass. */

#include "desktop_internal.h"
#include "dogeos_https.h"

#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LETTERS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
#define DIGITS "0123456789"
#define CODE_CHARS "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"

enum {
    PORT_MAX = 65535,
    DECIMAL = 10,
    CODE_GROUP = 5,
    CODE_LENGTH = CODE_GROUP + 1 + CODE_GROUP,
    KEY_LENGTH = 43,
    PASS_BODY_BYTES = 160,
    JSON_DEPTH = 4,
    MS_PER_SECOND = 1000,
    PAIR_SECONDS = 300,
    SLOW_DOWN_MS = 5 * MS_PER_SECOND,
    MAX_BACKOFF_MS = 10 * MS_PER_SECOND,
    SESSION_SECONDS = 3600,
    CHECK_MS = 30000,
    HTTP_OK = 200,
    HTTP_PENDING = 202,
    HTTP_FORBIDDEN = 403,
    HTTP_GONE = 410,
    HTTP_LIMIT = 429,
    HTTP_SERVER_ERROR = 500
};

typedef struct {
    const desktop_job_t *job;
    uint64_t deadline;
    uint64_t interval;
    char device[KEY_LENGTH + 1];
    char token[KEY_LENGTH + 1];
    char address[DOGEOS_ADDRESS_CHARS + 1];
    dogeos_event_t event;
} attempt_t;

typedef struct {
    long status;
    uint64_t sent;
    uint64_t retry;
    json_object *data;
} response_t;

/* Restrict navigation and the credential destination to one configured authority. */
static bool valid_origin(const char *origin);

/* Validate the same simple page paths accepted by the approval site. */
static bool valid_path(const char *path);

/* Erase application-owned buffers before releasing worker storage. */
static void erase(void *buffer, size_t size);

/* Make one fixed-route POST. Caller releases the returned JSON with json_object_put. */
static response_t post(const attempt_t *attempt, const char *route, const char *bearer);

/* Same ownership as post. Body stays on the worker stack through the request. */
static response_t post_json(const attempt_t *attempt, const char *route, const char *bearer,
                            const char *body);

/* Issue a pass for the current signed-in identity. Fail closed on an invalid response. */
static void issue_pass(const attempt_t *attempt, desktop_pass_t *pass);

/* Accept one complete JSON object. Return NULL on malformed or incomplete input. */
static json_object *parse_body(const https_reply_t *reply);

/* Borrow an exact, NUL-free string from the response or return an empty string. */
static const char *field(json_object *data, const char *name);

/* Return a positive integer in range, or zero for missing or invalid data. */
static uint64_t number(json_object *data, const char *name, uint64_t maximum);

/* Require the service's fixed-length base64url encoding. */
static bool valid_key(const char *text);

/* Use the service's remaining lifetime, conservatively including network time. */
static uint64_t deadline(const response_t *response, uint64_t seconds);

/* Capture a valid private code for cleanup even if the public response is unusable. */
static bool start_pair(attempt_t *attempt, const response_t *response);

/* Save the verified account and player once. Require an exact match on later checks. */
static bool accept_player(attempt_t *attempt, json_object *data);

/* Map exactly one poll to a retry, a new session or a terminal public result. */
static dogeos_kind_t redeem(attempt_t *attempt, const response_t *response);

/* Distinguish temporary service and transport failures from terminal protocol replies. */
static bool transient(long status);

/* Wait between polls without ever extending the original pairing deadline. */
static dogeos_kind_t pair(attempt_t *attempt);

/* Keep a verified session through transient failures until its original deadline. */
static void monitor(attempt_t *attempt);

bool desktop_site_init(desktop_site_t *site, const dogeos_desktop_config_t *config)
{
    assert(site && config);
    if (!config->chain || !valid_origin(config->origin) || !valid_path(config->pair_path))
        return false;
    const char *ca = config->ca_file ? config->ca_file : "";
    if (strlen(ca) >= sizeof(site->ca_file) || strlen(config->origin) >= sizeof(site->origin))
        return false;
    int n = snprintf(site->page, sizeof(site->page), "%s%s", config->origin, config->pair_path);
    if (n < 0 || (size_t)n >= sizeof(site->page))
        return false;
    memcpy(site->origin, config->origin, strlen(config->origin) + 1);
    memcpy(site->ca_file, ca, strlen(ca) + 1);
    site->manual = config->manual;
    site->chain = config->chain;
    return true;
}

void desktop_run(const desktop_job_t *job)
{
    assert(job && job->site && job->request);
    attempt_t attempt = {.job = job, .event.request = job->request};
    dogeos_kind_t kind = pair(&attempt);
    if (kind == DOGEOS_SIGNED_IN) {
        monitor(&attempt);
        kind = DOGEOS_EXPIRED;
    }
    dogeos_event_t closed = {.request = job->request, .kind = kind};
    desktop_publish(job, &closed, "");
    if (attempt.token[0] || attempt.device[0]) {
        bool session = attempt.token[0] != 0;
        response_t end = post(&attempt, session ? "logout" : "cancel",
                              session ? attempt.token : attempt.device);
        json_object_put(end.data);
    }
    erase(&attempt, sizeof(attempt));
}

static bool valid_origin(const char *origin)
{
    static const char prefix[] = "https://";
    if (!origin || strncmp(origin, prefix, sizeof(prefix) - 1))
        return false;
    const char *host = origin + sizeof(prefix) - 1;
    size_t n = strspn(host, LETTERS DIGITS ".-");
    if (!n || host[0] == '.' || host[n - 1] == '.' || strstr(host, ".."))
        return false;
    if (!host[n])
        return true;
    const char *port = host + n + 1;
    if (host[n] != ':' || !*port || port[strspn(port, DIGITS)])
        return false;
    unsigned long value = strtoul(port, NULL, DECIMAL);
    return value > 0 && value <= PORT_MAX;
}

static bool valid_path(const char *path)
{
    if (!path || path[0] != '/' || path[1] == '/' || path[strspn(path, LETTERS DIGITS "_./-")])
        return false;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' && p[1] == '.') {
            const char *end = p + sizeof("/.") - 1;
            if (*end == '.')
                ++end;
            if (!*end || *end == '/')
                return false;
        }
    }
    return true;
}

static void erase(void *buffer, size_t size)
{
    volatile unsigned char *p = buffer;
    while (size > 0) {
        *p++ = 0;
        --size;
    }
}

static response_t post(const attempt_t *attempt, const char *route, const char *bearer)
{
    return post_json(attempt, route, bearer, NULL);
}

static response_t post_json(const attempt_t *attempt, const char *route, const char *bearer,
                            const char *body)
{
    assert(attempt && route);
    const desktop_site_t *site = attempt->job->site;
    https_request_t request = {
        .origin = site->origin, .ca_file = site->ca_file, .route = route, .bearer = bearer,
        .should_abort = desktop_should_abort, .context = attempt->job->client, .body = body
    };
    https_reply_t reply;
    response_t response = {.sent = desktop_now()};
    https_post(&request, &reply);
    response.status = reply.status;
    response.retry = reply.retry_ms;
    if (reply.status)
        response.data = parse_body(&reply);
    erase(&reply, sizeof(reply));
    return response;
}

static json_object *parse_body(const https_reply_t *reply)
{
    assert(reply && reply->size <= HTTPS_BODY_LIMIT);
    json_tokener *parser = json_tokener_new_ex(JSON_DEPTH);
    if (!parser)
        return NULL;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    json_object *data = json_tokener_parse_ex(parser, reply->body, (int)reply->size);
    bool valid = json_tokener_get_parse_end(parser) == reply->size &&
                 json_object_is_type(data, json_type_object);
    json_tokener_free(parser);
    if (valid)
        return data;
    json_object_put(data);
    return NULL;
}

static const char *field(json_object *data, const char *name)
{
    assert(name != NULL);
    json_object *value = NULL;
    if (!data || !json_object_object_get_ex(data, name, &value) ||
        !json_object_is_type(value, json_type_string))
        return "";
    const char *text = json_object_get_string(value);
    return text && strlen(text) == (size_t)json_object_get_string_len(value) ? text : "";
}

static uint64_t number(json_object *data, const char *name, uint64_t maximum)
{
    assert(name && maximum);
    json_object *value = NULL;
    if (!data || !json_object_object_get_ex(data, name, &value) ||
        !json_object_is_type(value, json_type_int))
        return 0;
    int64_t n = json_object_get_int64(value);
    return n > 0 && (uint64_t)n <= maximum ? (uint64_t)n : 0;
}

static bool valid_key(const char *text)
{
    assert(text != NULL);
    return strlen(text) == KEY_LENGTH && strspn(text, LETTERS DIGITS "_-") == KEY_LENGTH;
}

static uint64_t deadline(const response_t *response, uint64_t seconds)
{
    assert(response && seconds);
    uint64_t ms = number(response->data, "expiresInMs", seconds * MS_PER_SECOND);
    return response->sent + ms;
}

static bool start_pair(attempt_t *attempt, const response_t *response)
{
    assert(attempt && response);
    const char *device = field(response->data, "deviceCode");
    if (response->status != HTTP_OK || !valid_key(device))
        return false;
    memcpy(attempt->device, device, sizeof(attempt->device));
    const char *code = field(response->data, "code");
    attempt->deadline = deadline(response, PAIR_SECONDS);
    attempt->interval = number(response->data, "interval", PAIR_SECONDS) * MS_PER_SECOND;
    if (!attempt->interval || strlen(code) != CODE_LENGTH || code[CODE_GROUP] != '-' ||
        strspn(code, CODE_CHARS) != CODE_GROUP ||
        strspn(code + CODE_GROUP + 1, CODE_CHARS) != CODE_GROUP)
        return false;
    attempt->event.kind = DOGEOS_PAIRING;
    memcpy(attempt->event.text, code, CODE_LENGTH);
    return true;
}

static bool accept_player(attempt_t *attempt, json_object *data)
{
    assert(attempt != NULL);
    const char *player = field(data, "playerId");
    const char *address = field(data, "address");
    if (number(data, "chainId", UINT32_MAX) != attempt->job->site->chain ||
        !valid_key(player) || !strcmp(player, attempt->token) || !strcmp(player, attempt->device))
        return false;
    if (attempt->address[0])
        return !strcmp(address, attempt->address) && !strcmp(player, attempt->event.text);
    const size_t prefix = sizeof("0x") - 1;
    if (strlen(address) != DOGEOS_ADDRESS_CHARS || strncmp(address, "0x", prefix) ||
        strspn(address + prefix, DIGITS "abcdefABCDEF") != DOGEOS_ADDRESS_CHARS - prefix ||
        strspn(address + prefix, "0") == DOGEOS_ADDRESS_CHARS - prefix)
        return false;
    memcpy(attempt->address, address, sizeof(attempt->address));
    memcpy(attempt->event.text, player, KEY_LENGTH + 1);
    return true;
}

static dogeos_kind_t redeem(attempt_t *attempt, const response_t *response)
{
    assert(attempt && response);
    json_object *data = response->data;
    if (response->status == HTTP_PENDING && !strcmp(field(data, "status"), "pending"))
        return DOGEOS_PENDING;
    if (transient(response->status))
        return DOGEOS_PENDING;
    if (response->status == HTTP_GONE && !strcmp(field(data, "error"), "invalid_pair")) {
        erase(attempt->device, sizeof(attempt->device));
        return DOGEOS_EXPIRED;
    }
    if (response->status == HTTP_FORBIDDEN && !strcmp(field(data, "error"), "denied")) {
        erase(attempt->device, sizeof(attempt->device));
        return DOGEOS_REJECTED;
    }
    const char *token = field(data, "token");
    if (response->status != HTTP_OK || !valid_key(token) || !strcmp(token, attempt->device))
        return DOGEOS_FAILED;
    memcpy(attempt->token, token, sizeof(attempt->token));
    if (!accept_player(attempt, data))
        return DOGEOS_FAILED;
    if (desktop_now() >= attempt->deadline)
        return DOGEOS_EXPIRED;
    attempt->deadline = deadline(response, SESSION_SECONDS);
    if (desktop_now() >= attempt->deadline)
        return DOGEOS_EXPIRED;
    erase(attempt->device, sizeof(attempt->device));
    attempt->event.kind = DOGEOS_SIGNED_IN;
    desktop_publish(attempt->job, &attempt->event, field(data, "itemId"));
    return DOGEOS_SIGNED_IN;
}

static bool transient(long status)
{
    return !status || status == HTTP_LIMIT || status >= HTTP_SERVER_ERROR;
}

static dogeos_kind_t pair(attempt_t *attempt)
{
    assert(attempt != NULL);
    response_t response = post(attempt, "start", NULL);
    bool valid = start_pair(attempt, &response);
    json_object_put(response.data);
    if (!valid)
        return DOGEOS_FAILED;
    if (desktop_now() >= attempt->deadline)
        return DOGEOS_EXPIRED;
    desktop_publish(attempt->job, &attempt->event, "");
    uint64_t backoff = 0;
    for (;;) {
        uint64_t wait = response.retry > attempt->interval ? response.retry : attempt->interval;
        if (backoff > wait)
            wait = backoff;
        uint64_t next = desktop_now() + wait;
        if (!desktop_wait(attempt->job, next < attempt->deadline ? next : attempt->deadline))
            return DOGEOS_CANCELLED;
        if (desktop_now() >= attempt->deadline)
            return DOGEOS_EXPIRED;
        response = post(attempt, "redeem", attempt->device);
        dogeos_kind_t result = redeem(attempt, &response);
        json_object_put(response.data);
        if (result != DOGEOS_PENDING)
            return result;
        /* Only transport loss backs off. A reply restores the service's polling floor. */
        backoff = response.status ? 0 : wait + wait;
        if (backoff > MAX_BACKOFF_MS)
            backoff = MAX_BACKOFF_MS;
        if (response.status == HTTP_LIMIT)
            attempt->interval += SLOW_DOWN_MS;
    }
}

static void issue_pass(const attempt_t *attempt, desktop_pass_t *pass)
{
    assert(attempt && pass && pass->match[0]);
    char body[PASS_BODY_BYTES];
    int n = snprintf(body, sizeof(body), "{\"match\":\"%s\",\"playerId\":\"%s\"}",
                     pass->match, attempt->event.text);
    if (n > 0 && (size_t)n < sizeof(body)) {
        response_t response = post_json(attempt, "pass", attempt->token, body);
        const char *value = field(response.data, "pass");
        if (response.status == HTTP_OK && valid_key(value) && strcmp(value, attempt->token) &&
            strcmp(value, attempt->event.text) && desktop_now() < attempt->deadline)
            memcpy(pass->value, value, sizeof(pass->value));
        json_object_put(response.data);
    }
    desktop_complete(attempt->job, pass);
    erase(pass, sizeof(*pass));
}

static void monitor(attempt_t *attempt)
{
    assert(attempt && attempt->token[0]);
    uint64_t next = desktop_now() + CHECK_MS;
    for (;;) {
        if (!desktop_wait(attempt->job, next < attempt->deadline ? next : attempt->deadline) ||
            desktop_now() >= attempt->deadline)
            return;
        desktop_pass_t pass = {0};
        if (desktop_now() < next && desktop_pending(attempt->job, &pass)) {
            issue_pass(attempt, &pass);
            continue;
        }
        response_t response = post(attempt, "session", attempt->token);
        bool valid = response.status == HTTP_OK && accept_player(attempt, response.data);
        if (valid) {
            uint64_t until = deadline(&response, SESSION_SECONDS);
            if (until < attempt->deadline)
                attempt->deadline = until;
        }
        /* Keep sign-in on transient errors, but only show a freshly verified item. */
        if (desktop_now() < attempt->deadline && (valid || transient(response.status))) {
            const char *item = valid ? field(response.data, "itemId") : "";
            desktop_publish(attempt->job, &attempt->event, item);
        }
        json_object_put(response.data);
        if (!valid && !transient(response.status))
            return;
        next = desktop_now() + (response.retry > CHECK_MS ? response.retry : CHECK_MS);
    }
}
