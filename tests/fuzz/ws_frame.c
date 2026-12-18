/* Replays a sequence of frames into one message accumulator without using sockets. */

#include <stdlib.h>

#include "ws.h"

/* libFuzzer supplies the entry point name, return type and borrowed input. */
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    ws_message_t message = {0};
    bool masked = size >= WS_BASE && (bytes[1] & WS_MASK_FLAG) != 0;
    ws_span_t input = {.bytes = bytes, .size = size};
    while (input.size != 0) {
        ws_result_t out = {0};
        ws_status_t status = ws_frame(&message, &out, input, masked);
        if (status != WS_READY)
            break;
        if (out.consumed == 0 || out.consumed > input.size || message.size > NET_DATAGRAM_BYTES)
            abort();
        input.bytes += out.consumed;
        input.size -= out.consumed;
    }
    return 0;
}
