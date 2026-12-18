/* Exercises both sides of the HTTP upgrade using the native carrier's pure parser. */

#include <stdlib.h>

#include "ws.h"

/* libFuzzer supplies the entry point name, return type and borrowed input. */
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    static const char *const origins[] = {"http://localhost"};
    net_config_t config = {.origins = origins, .origin_count = 1};
    char accept[WS_ACCEPT_CHARS + 1] = {0};
    size_t consumed = 0;
    ws_span_t input = {.bytes = bytes, .size = size};
    ws_status_t request = ws_request(accept, &consumed, input, &config);
    if (request == WS_READY && (consumed > size || consumed > WS_HEADER_BYTES))
        abort();
    ws_status_t response = ws_response(&consumed, input, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    if (response == WS_READY && (consumed > size || consumed > WS_HEADER_BYTES))
        abort();
    return 0;
}
