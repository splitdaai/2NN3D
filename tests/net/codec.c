/* RFC vectors and binary message boundaries exercise the native WebSocket wire codec. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ws.h"

#define SAMPLE_KEY "dGhlIHNhbXBsZSBub25jZQ=="
#define SAMPLE_ACCEPT "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
#define SAMPLE_ORIGIN "http://example.com"

static const char *const CODEC_ORIGINS[] = {SAMPLE_ORIGIN};

/* Compares a SHA-1 result with the published hexadecimal digest. */
static bool digest_is(const uint8_t *input, size_t size, const char *expected);
/* Verify singleton rejection with repeated list headers at the field limit. */
static bool codec_check_headers(void);
/* Check length-delimited reasons and the reserved range of close codes. */
static bool codec_check_close(void);
/* Checks the HTTP challenge, origin policy and split headers. */
static bool codec_check_upgrade(void);
/* Checks fragment capacity from the continuation header, before payload bytes arrive. */
static bool codec_check_limits(void);
/* Check that a control frame leaves the partial message intact. */
static bool codec_check_fragments(void);
/* Exercise complete and partial length encodings. */
static bool codec_check_lengths(void);

int main(void)
{
    static const char multi[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    static uint8_t million[1000000];
    memset(million, 'a', sizeof(million));
    uint8_t repeated[640];
    for (size_t i = 0; i < sizeof(repeated); i++)
        repeated[i] = (uint8_t)('0' + i % 8);
    if (!digest_is(repeated, sizeof(repeated), "dea356a2cddd90c7a7ecedc5ebb563934f460452") ||
        !digest_is((const uint8_t *)"abc", 3, "a9993e364706816aba3e25717850c26c9cd0d89d") ||
        !digest_is((const uint8_t *)multi, strlen(multi),
                   "84983e441c3bd26ebaae4aa1f95129e5e54670f1") ||
        !digest_is(million, sizeof(million), "34aa973cd4c4daa4f61eeb2bdbad27316534016f") ||
        !codec_check_upgrade() || !codec_check_headers() || !codec_check_close() ||
        !codec_check_limits() || !codec_check_lengths() || !codec_check_fragments())
        return EXIT_FAILURE;
    puts("SHA-1 vectors, HTTP upgrade and binary frame checks passed");
    return EXIT_SUCCESS;
}

static bool digest_is(const uint8_t *input, size_t size, const char *expected)
{
    uint8_t digest[WS_DIGEST_BYTES];
    char hex[WS_DIGEST_BYTES * 2 + 1];
    ws_sha1(digest, input, size);
    for (size_t i = 0; i < sizeof(digest); i++)
        (void)snprintf(hex + i * 2, 3, "%02x", (unsigned)digest[i]);
    return strcmp(hex, expected) == 0;
}

static bool codec_check_headers(void)
{
    net_config_t config = {.origins = CODEC_ORIGINS, .origin_count = 1};
    static const char prefix[] =
        "GET / HTTP/1.1\r\nHost: example.com\r\nUpgrade: websocket\r\nConnection: keep-alive\r\n"
        "Connection: , \tUpgrade \t,other\r\nSec-WebSocket-Key: " SAMPLE_KEY "\r\n"
        "Origin:\t" SAMPLE_ORIGIN " \t\r\nSec-WebSocket-Version: 13\r\n";
    static const char extra[] = "Other: value\r\n";
    static const char duplicate[] = "hOsT: example.com\r\n\r\n";
    enum { REQUIRED_FIELDS = 7 };
    _Static_assert(sizeof(prefix) + WS_HEADERS * sizeof(extra) < WS_HEADER_BYTES,
                   "header count must be reached before the byte limit");
    uint8_t bytes[WS_HEADER_BYTES] = {0};
    memcpy(bytes, prefix, sizeof(prefix) - 1);
    ws_span_t input = {.bytes = bytes, .size = sizeof(prefix) - 1};
    memcpy(bytes + input.size, duplicate, sizeof(duplicate) - 1);
    input.size += sizeof(duplicate) - 1;
    char accept[WS_ACCEPT_CHARS + 1] = {0};
    size_t used = 0;
    ws_status_t status = ws_request(accept, &used, input, &config);
    if (status != WS_INVALID)
        return false;
    static const char end[] = "\r\n";
    size_t offset = sizeof(prefix) - 1;
    for (size_t count = REQUIRED_FIELDS; count <= WS_HEADERS; ++count) {
        memcpy(bytes + offset, extra, sizeof(extra) - 1);
        offset += sizeof(extra) - 1;
        memcpy(bytes + offset, end, sizeof(end) - 1);
        input.size = offset + sizeof(end) - 1;
        status = ws_request(accept, &used, input, &config);
        if (count == WS_HEADERS)
            return status == WS_INVALID;
        if (status != WS_READY || used != input.size)
            return false;
    }
    return false;
}

static bool codec_check_close(void)
{
    static const uint8_t reason[] = {0x03, 0xe8, 'a', 0, 0xf0, 0x90, 0x80, 0x80};
    static const uint8_t reserved[] = {0x07, 0xd0}; /* Code 2000 in network order. */
    ws_span_t payload = {.bytes = reason, .size = sizeof(reason)};
    uint8_t frame[WS_FRAME_BYTES] = {0};
    ws_span_t input = {.bytes = frame, .size = ws_write(frame, WS_CLOSE, payload, NULL)};
    ws_message_t message = {0};
    ws_result_t out = {0};
    ws_status_t valid = ws_frame(&message, &out, input, false);
    if (valid != WS_READY || out.size != payload.size || memcmp(out.bytes, reason, out.size))
        return false;
    --payload.size;
    input.size = ws_write(frame, WS_CLOSE, payload, NULL);
    ws_status_t truncated = ws_frame(&message, &out, input, false);
    if (truncated != WS_INVALID)
        return false;
    payload = (ws_span_t){.bytes = reserved, .size = sizeof(reserved)};
    input.size = ws_write(frame, WS_CLOSE, payload, NULL);
    return ws_frame(&message, &out, input, false) == WS_INVALID;
}

static bool codec_check_upgrade(void)
{
    net_config_t config = {.origins = CODEC_ORIGINS, .origin_count = 1};
    static const uint8_t request[] =
        "GET /chat HTTP/1.1\r\nHost: server.example.com\r\nUpgrade: WebSocket\r\n"
        "Connection: keep-alive, Upgrade\r\nSec-WebSocket-Key: " SAMPLE_KEY "\r\n"
        "Origin: " SAMPLE_ORIGIN "\r\nSec-WebSocket-Version: 13\r\n\r\n";
    char accept[WS_ACCEPT_CHARS + 1] = {0};
    size_t used = 0;
    ws_span_t input = {.bytes = request};
    for (size_t i = 0; i < sizeof(request) - 1; i++) {
        input.size = i;
        ws_status_t partial = ws_request(accept, &used, input, &config);
        if (partial != WS_MORE)
            return false;
    }
    input.size = sizeof(request);
    ws_status_t status = ws_request(accept, &used, input, &config);
    if (status != WS_READY || used != sizeof(request) - 1 || strcmp(accept, SAMPLE_ACCEPT) != 0)
        return false;
    config.origin_count = 0;
    return ws_request(accept, &used, input, &config) == WS_INVALID;
}

static bool codec_check_limits(void)
{
    ws_message_t message = {0};
    ws_result_t out = {0};
    uint8_t bytes[NET_DATAGRAM_BYTES] = {0};
    uint8_t frame[WS_FRAME_BYTES] = {0};
    ws_span_t payload = {.bytes = bytes, .size = sizeof(bytes)};
    ws_span_t input = {.bytes = frame, .size = ws_write(frame, WS_BINARY, payload, NULL)};
    ws_status_t masked = ws_frame(&message, &out, input, true);
    if (masked != WS_INVALID)
        return false;
    frame[0] = WS_BINARY;
    ws_status_t status = ws_frame(&message, &out, input, false);
    if (status != WS_READY || !message.fragmented || message.size != NET_DATAGRAM_BYTES)
        return false;
    static const uint8_t continuation[] = {0x80, 1};
    ws_span_t tail = {.bytes = continuation, .size = sizeof(continuation)};
    return ws_frame(&message, &out, tail, false) == WS_INVALID;
}

static bool codec_check_lengths(void)
{
    static const uint8_t mask[] = {12, 27, 86, 102};
    uint8_t bytes[NET_DATAGRAM_BYTES] = {7, 9};
    uint8_t frame[WS_FRAME_BYTES] = {0};
    ws_message_t message = {0};
    ws_result_t out = {0};
    ws_span_t payload = {.bytes = bytes, .size = sizeof(bytes)};
    ws_span_t input = {.bytes = frame, .size = ws_write(frame, WS_BINARY, payload, mask)};
    ws_status_t unmasked = ws_frame(&message, &out, input, false);
    --input.size;
    ws_status_t partial = ws_frame(&message, &out, input, true);
    ++input.size;
    ws_status_t complete = ws_frame(&message, &out, input, true);
    if (unmasked != WS_INVALID || partial != WS_MORE || complete != WS_READY || !out.message ||
        message.size != sizeof(bytes) || memcmp(message.bytes, bytes, sizeof(bytes)) != 0)
        return false;
    static const uint8_t length[] = {0x82, 127, 0, 0, 0, 0, 0, 1, 0, 0};
    ws_span_t large = {.bytes = length, .size = sizeof(length) - 1};
    partial = ws_frame(&message, &out, large, false);
    ++large.size;
    complete = ws_frame(&message, &out, large, false);
    return partial == WS_MORE && complete == WS_INVALID;
}

static bool codec_check_fragments(void)
{
    static const uint8_t mask[] = {1, 2, 3, 4};
    static const uint8_t bytes[] = {7, 9};
    uint8_t frame[WS_FRAME_BYTES] = {0};
    ws_message_t message = {0};
    ws_result_t out = {0};
    ws_span_t payload = {.bytes = bytes, .size = 1};
    ws_span_t input = {.bytes = frame};
    input.size = ws_write(frame, WS_BINARY, payload, mask);
    frame[0] = WS_BINARY;
    ws_status_t start = ws_frame(&message, &out, input, true);
    if (start != WS_READY || out.message)
        return false;
    input.size = ws_write(frame, WS_PING, payload, mask);
    ws_status_t ping = ws_frame(&message, &out, input, true);
    if (ping != WS_READY || out.bytes[0] != bytes[0])
        return false;
    ++payload.bytes;
    input.size = ws_write(frame, WS_CONTINUE, payload, mask);
    ws_status_t complete = ws_frame(&message, &out, input, true);
    if (complete != WS_READY || !out.message || message.size != 2 ||
        memcmp(message.bytes, bytes, 2) != 0)
        return false;
    input.size = ws_write(frame, WS_PING, payload, mask);
    frame[0] = WS_PING; /* Control frames must have FIN set. */
    return ws_frame(&message, &out, input, true) == WS_INVALID;
}
