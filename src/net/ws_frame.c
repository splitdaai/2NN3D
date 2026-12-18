/* ws_frame.c: binary frames, interleaved controls and bounded fragment reassembly. */

#include <assert.h>
#include <string.h>

#include "utf8.h"
#include "ws.h"

enum {
    WS_FIN = 128,
    WS_RSV = 112,
    WS_OPCODE = 15,
    WS_EXT16 = 126,
    WS_EXT64 = 127,
    WS_BITS = 8,
    WS_SHORT = 2,
    WS_LONG = 8,
    WS_CLOSE_NORMAL = 1000,
    WS_CLOSE_RESERVED = 1004,
    WS_CLOSE_NO_STATUS = 1005,
    WS_CLOSE_ABNORMAL = 1006,
    WS_CLOSE_LAST_STANDARD = 1014,
    WS_CLOSE_FIRST_REGISTERED = 3000,
    WS_CLOSE_LAST_PRIVATE = 4999
};

/* Check two required frame bytes against the expected frame state. */
static bool ws_is_header_valid(const uint8_t *bytes, bool masked, bool fragmented);

/* Read a borrowed frame's length into required outputs. Report incomplete or invalid input. */
static ws_status_t ws_length(uint64_t *out, size_t *header, ws_span_t input);

/* Copy a borrowed payload to required storage. A NULL key leaves bytes unchanged. */
static void ws_copy_payload(uint8_t *out, ws_span_t payload, const uint8_t *key);

/* Check the code of a borrowed close payload, including any UTF-8 reason. */
static bool ws_is_close_valid(const uint8_t *bytes, size_t size);

ws_status_t ws_frame(ws_message_t *message, ws_result_t *out, ws_span_t input, bool masked)
{
    assert(message && out);
    assert(input.bytes || !input.size);
    if (input.size < WS_BASE)
        return WS_MORE;
    const uint8_t *bytes = input.bytes;
    if (!ws_is_header_valid(bytes, masked, message->fragmented))
        return WS_INVALID;
    uint8_t opcode = bytes[0] & WS_OPCODE;
    bool control = opcode >= WS_CLOSE;
    uint64_t length = 0;
    size_t header = 0;
    ws_status_t status = ws_length(&length, &header, input);
    if (status != WS_READY)
        return status;
    size_t used = !control && message->fragmented ? message->size : 0;
    if (length > (control ? WS_CONTROL_BYTES : NET_DATAGRAM_BYTES - used))
        return WS_INVALID;
    const uint8_t *key = masked ? bytes + header : NULL;
    header += masked ? WS_MASK_BYTES : 0;
    if (input.size < header + length)
        return WS_MORE;
    *out = (ws_result_t){.opcode = opcode, .consumed = header + (size_t)length};
    uint8_t *dest = control ? out->bytes : message->bytes + used;
    ws_span_t payload = {.bytes = bytes + header, .size = (size_t)length};
    ws_copy_payload(dest, payload, key);
    if (control) {
        out->size = (size_t)length;
        return opcode == WS_CLOSE && !ws_is_close_valid(dest, out->size) ? WS_INVALID : WS_READY;
    }
    bool fin = (bytes[0] & WS_FIN) != 0;
    message->size = used + payload.size;
    message->fragmented = !fin;
    out->message = fin;
    return WS_READY;
}

size_t ws_write(uint8_t *out, uint8_t opcode, ws_span_t payload, const uint8_t *mask)
{
    assert(out != NULL);
    assert(payload.size <= NET_DATAGRAM_BYTES);
    size_t size = payload.size;
    out[0] = WS_FIN | opcode;
    size_t header = WS_BASE;
    if (size <= WS_CONTROL_BYTES) {
        out[1] = (uint8_t)size;
    } else {
        out[1] = WS_EXT16;
        out[header] = (uint8_t)(size >> WS_BITS);
        out[header + 1] = (uint8_t)size;
        header += WS_SHORT;
    }
    if (mask != NULL) {
        out[1] |= WS_MASK_FLAG;
        memcpy(out + header, mask, WS_MASK_BYTES);
        header += WS_MASK_BYTES;
    }
    ws_copy_payload(out + header, payload, mask);
    return header + size;
}

static bool ws_is_header_valid(const uint8_t *bytes, bool masked, bool fragmented)
{
    assert(bytes != NULL);
    bool has_mask = (bytes[1] & WS_MASK_FLAG) != 0;
    if ((bytes[0] & WS_RSV) || has_mask != masked)
        return false;
    uint8_t opcode = bytes[0] & WS_OPCODE;
    if (opcode >= WS_CLOSE)
        return (bytes[0] & WS_FIN) && opcode <= WS_PONG;
    return opcode == (fragmented ? WS_CONTINUE : WS_BINARY);
}

static ws_status_t ws_length(uint64_t *out, size_t *header, ws_span_t input)
{
    assert(out && header);
    assert(input.bytes && input.size >= WS_BASE);
    uint8_t tag = input.bytes[1] & WS_EXT64;
    *header = WS_BASE;
    if (tag < WS_EXT16) {
        *out = tag;
        return WS_READY;
    }
    size_t width = tag == WS_EXT16 ? WS_SHORT : WS_LONG;
    if (input.size < WS_BASE + width)
        return WS_MORE;
    uint64_t value = 0;
    for (size_t i = 0; i < width; i++) {
        value = (value << WS_BITS) | input.bytes[WS_BASE + i];
    }
    if (value < WS_EXT16 || (width == WS_LONG && (value <= UINT16_MAX || value > INT64_MAX)))
        return WS_INVALID;
    *header += width;
    *out = value;
    return WS_READY;
}

static void ws_copy_payload(uint8_t *out, ws_span_t payload, const uint8_t *key)
{
    assert(out != NULL);
    assert(payload.bytes || !payload.size);
    for (size_t i = 0; i < payload.size; ++i) {
        uint8_t mask = key ? key[i % WS_MASK_BYTES] : 0;
        out[i] = payload.bytes[i] ^ mask;
    }
}

static bool ws_is_close_valid(const uint8_t *bytes, size_t size)
{
    assert(bytes != NULL);
    assert(size <= WS_CONTROL_BYTES);
    if (size < WS_SHORT)
        return size == 0;
    uint32_t code = ((uint32_t)bytes[0] << WS_BITS) | bytes[1];
    if (code < WS_CLOSE_NORMAL || code == WS_CLOSE_RESERVED || code == WS_CLOSE_NO_STATUS ||
        code == WS_CLOSE_ABNORMAL || code > WS_CLOSE_LAST_PRIVATE)
        return false;
    if (code > WS_CLOSE_LAST_STANDARD && code < WS_CLOSE_FIRST_REGISTERED)
        return false;
    return utf8_is_valid(bytes + WS_SHORT, size - WS_SHORT);
}
