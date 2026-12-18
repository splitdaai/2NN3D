/* ws_http.c: bounded HTTP upgrade parsing for the native WebSocket carrier. */

#include <assert.h>
#include <string.h>

#include "ws.h"

enum {
    WS_DELETE = 127,
    WS_KEY_PADDING = 2,
    WS_KEY_DATA = WS_KEY_CHARS - WS_KEY_PADDING
};

enum {
    WS_HOST,
    WS_ORIGIN,
    WS_KEY,
    WS_VERSION,
    WS_ACCEPT,
    WS_SINGLETONS
};

#define WS_LINE_END "\r\n"
#define WS_HEADER_END WS_LINE_END WS_LINE_END
#define WS_UPGRADE "upgrade"
#define WS_SPACE " \t"
#define WS_ALPHANUMERIC "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
#define WS_NAME_CHARS WS_ALPHANUMERIC "!#$%&'*+-.^_`|~"
#define WS_KEY_CHARS_BASE64 WS_ALPHANUMERIC "+/"

static const char *const WS_NAMES[WS_SINGLETONS] = {
    [WS_HOST] = "host",
    [WS_ORIGIN] = "origin",
    [WS_KEY] = "sec-websocket-key",
    [WS_VERSION] = "sec-websocket-version",
    [WS_ACCEPT] = "sec-websocket-accept"
};

/* All pointers borrow terminated strings in text. A NULL singleton has not appeared yet. */
typedef struct {
    char text[WS_HEADER_BYTES + 1];
    const char *start;
    const char *fields[WS_SINGLETONS];
    bool connection;
    bool upgrade;
    bool extension;
} ws_headers_t;

/* Fill required header storage from borrowed input. Report malformed or incomplete headers. */
static ws_status_t ws_headers(ws_headers_t *headers, size_t *consumed, ws_span_t input);

/* Locate the end of a borrowed header. Write its byte count only for a complete header. */
static ws_status_t ws_header_size(size_t *consumed, ws_span_t input);

/* Consume one required header line in place. Reject invalid names or repeated singletons. */
static ws_status_t ws_field(ws_headers_t *headers, char *line);

/* Match a required ASCII name against exactly size bytes of borrowed text, ignoring case. */
static bool ws_is_equal(const char *text, size_t size, const char *name);

/* Find the required token in a borrowed comma-separated list with optional whitespace. */
static bool ws_has_token(const char *list, const char *name);

/* Return the length of a required span excluding trailing HTTP whitespace. */
static size_t ws_trimmed_size(const char *text, size_t size);

/* True for a canonical Base64 nonce. A missing key is invalid. */
static bool ws_is_key_valid(const char *key);

/* Check the request line against the origin policy. Both borrowed inputs are required. */
static bool ws_is_allowed(const ws_headers_t *headers, const net_config_t *config);

ws_status_t ws_request(char accept[WS_ACCEPT_CHARS + 1], size_t *consumed, ws_span_t input,
                       const net_config_t *config)
{
    assert(accept && consumed);
    assert(config != NULL);
    ws_headers_t headers = {0};
    ws_status_t status = ws_headers(&headers, consumed, input);
    if (status != WS_READY)
        return status;
    const char *key = headers.fields[WS_KEY];
    const char *version = headers.fields[WS_VERSION];
    if (!ws_is_allowed(&headers, config) || !ws_is_key_valid(key) || !version ||
        strcmp(version, "13") != 0)
        return WS_INVALID;
    ws_accept_key(accept, key);
    return WS_READY;
}

ws_status_t ws_response(size_t *consumed, ws_span_t input, const char *accept)
{
    assert(consumed != NULL);
    assert(accept != NULL);
    ws_headers_t headers = {0};
    ws_status_t status = ws_headers(&headers, consumed, input);
    if (status != WS_READY)
        return status;
    static const char prefix[] = "HTTP/1.1 101 ";
    if (strncmp(headers.start, prefix, sizeof(prefix) - 1) != 0 || !headers.connection ||
        !headers.upgrade || headers.extension)
        return WS_INVALID;
    const char *key = headers.fields[WS_ACCEPT];
    return key && strcmp(key, accept) == 0 ? WS_READY : WS_INVALID;
}

static ws_status_t ws_headers(ws_headers_t *headers, size_t *consumed, ws_span_t input)
{
    assert(headers && consumed);
    ws_status_t status = ws_header_size(consumed, input);
    if (status != WS_READY)
        return status;
    assert(*consumed <= WS_HEADER_BYTES);
    memcpy(headers->text, input.bytes, *consumed);
    headers->start = headers->text;
    char *line = strstr(headers->text, WS_LINE_END);
    assert(line != NULL);
    if (line == headers->text)
        return WS_INVALID;
    *line = '\0';
    line += sizeof(WS_LINE_END) - 1;
    for (size_t i = 0; i < WS_HEADERS && *line != '\r'; ++i) {
        char *next = strstr(line, WS_LINE_END);
        assert(next != NULL);
        *next = '\0';
        status = ws_field(headers, line);
        if (status != WS_READY)
            return status;
        line = next + sizeof(WS_LINE_END) - 1;
    }
    return *line == '\r' ? WS_READY : WS_INVALID;
}

static ws_status_t ws_header_size(size_t *consumed, ws_span_t input)
{
    assert(consumed != NULL);
    assert(input.bytes || !input.size);
    size_t limit = input.size < WS_HEADER_BYTES ? input.size : WS_HEADER_BYTES;
    const size_t ending = sizeof(WS_HEADER_END) - 1;
    for (size_t i = 0; i < limit; ++i) {
        uint8_t byte = input.bytes[i];
        if ((byte < ' ' && byte != '\t' && byte != '\r' && byte != '\n') || byte >= WS_DELETE)
            return WS_INVALID;
        if ((byte == '\n') != (i > 0 && input.bytes[i - 1] == '\r'))
            return WS_INVALID;
        if (i + 1 >= ending && memcmp(input.bytes + i + 1 - ending, WS_HEADER_END, ending) == 0) {
            *consumed = i + 1;
            return WS_READY;
        }
    }
    return limit == WS_HEADER_BYTES ? WS_INVALID : WS_MORE;
}

static ws_status_t ws_field(ws_headers_t *headers, char *line)
{
    assert(headers != NULL);
    assert(line != NULL);
    size_t length = strspn(line, WS_NAME_CHARS);
    if (!length || line[length] != ':')
        return WS_INVALID;
    char *value = line + length + 1;
    value += strspn(value, WS_SPACE);
    value[ws_trimmed_size(value, strlen(value))] = '\0';
    for (size_t i = 0; i < WS_SINGLETONS; ++i) {
        if (!ws_is_equal(line, length, WS_NAMES[i]))
            continue;
        if (headers->fields[i] || !*value)
            return WS_INVALID;
        headers->fields[i] = value;
        return WS_READY;
    }
    if (ws_is_equal(line, length, "connection")) {
        headers->connection |= ws_has_token(value, WS_UPGRADE);
    } else if (ws_is_equal(line, length, WS_UPGRADE)) {
        headers->upgrade |= ws_has_token(value, "websocket");
    } else if (ws_is_equal(line, length, "sec-websocket-extensions") ||
               ws_is_equal(line, length, "sec-websocket-protocol")) {
        headers->extension = true;
    }
    return WS_READY;
}

static bool ws_is_equal(const char *text, size_t size, const char *name)
{
    assert(text && name);
    if (strlen(name) != size)
        return false;
    for (size_t i = 0; i < size; i++) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        if (c != name[i])
            return false;
    }
    return true;
}

static bool ws_has_token(const char *list, const char *name)
{
    assert(list && name);
    size_t size = strlen(list);
    for (size_t offset = 0; offset < size;) {
        const char *token = list + offset;
        token += strspn(token, WS_SPACE);
        size_t length = strcspn(token, ",");
        if (ws_is_equal(token, ws_trimmed_size(token, length), name))
            return true;
        offset = (size_t)(token - list) + length + 1;
    }
    return false;
}

static size_t ws_trimmed_size(const char *text, size_t size)
{
    assert(text != NULL);
    while (size && (text[size - 1] == ' ' || text[size - 1] == '\t')) {
        --size;
    }
    return size;
}

static bool ws_is_key_valid(const char *key)
{
    if (!key || strlen(key) != WS_KEY_CHARS || strspn(key, WS_KEY_CHARS_BASE64) != WS_KEY_DATA)
        return false;
    return strcmp(key + WS_KEY_DATA, "==") == 0 && strchr("AQgw", key[WS_KEY_DATA - 1]) != NULL;
}

static bool ws_is_allowed(const ws_headers_t *headers, const net_config_t *config)
{
    assert(headers && headers->start);
    assert(config != NULL);
    static const char prefix[] = "GET /";
    const char *origin = headers->fields[WS_ORIGIN];
    if (!headers->connection || !headers->upgrade || !headers->fields[WS_HOST] || !origin ||
        strncmp(headers->start, prefix, sizeof(prefix) - 1) != 0)
        return false;
    const char *path = headers->start + sizeof(prefix) - 1;
    size_t length = strcspn(path, WS_SPACE);
    if (strcmp(path + length, " HTTP/1.1") != 0)
        return false;
    for (size_t i = 0; i < config->origin_count; i++) {
        if (strcmp(config->origins[i], origin) == 0)
            return true;
    }
    return false;
}
