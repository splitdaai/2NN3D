#ifndef NN_WS_H
#define NN_WS_H

#include "nn3d/net.h"

enum {
    WS_HEADER_BYTES = 4096,
    WS_HEADERS = 32,
    WS_KEY_CHARS = 24,
    WS_ACCEPT_CHARS = 28,
    WS_NONCE_BYTES = 16,
    WS_DIGEST_BYTES = 20,
    WS_CONTROL_BYTES = 125,
    WS_BASE = 2,
    WS_MASK_FLAG = 128,
    WS_MASK_BYTES = 4,
    WS_FRAME_HEADER = 14,
    WS_CONTINUE = 0,
    WS_BINARY = 2,
    WS_CLOSE = 8,
    WS_PING = 9,
    WS_PONG = 10,
    WS_FRAME_BYTES = NET_DATAGRAM_BYTES + WS_FRAME_HEADER
};
typedef enum { WS_READY = 0, WS_MORE, WS_INVALID } ws_status_t;

/* Borrow exactly size bytes for one codec call. Only an empty span permits NULL. */
typedef struct {
    const uint8_t *bytes;
    size_t size;
} ws_span_t;

typedef struct {
    uint8_t bytes[NET_DATAGRAM_BYTES];
    size_t size;
    bool fragmented;
} ws_message_t;
typedef struct {
    uint8_t opcode;
    uint8_t bytes[WS_CONTROL_BYTES];
    size_t size;
    size_t consumed;
    bool message;
} ws_result_t;

/* Computes the standard SHA-1 digest for the HTTP upgrade. */
void ws_sha1(uint8_t out[WS_DIGEST_BYTES], const uint8_t *bytes, size_t size);
/* Encodes bytes into caller storage of at least 4 * ceil(size/3) + 1 characters. */
void ws_base64(char *out, const uint8_t *bytes, size_t size);
/* Computes the accept header from a validated, terminated nonce. */
void ws_accept_key(char out[WS_ACCEPT_CHARS + 1], const char *key);
/* Check a borrowed request against the required config. Write the accept key to caller
 * storage on success. Both outputs are required. Return WS_MORE or WS_INVALID on failure. */
ws_status_t ws_request(char accept[WS_ACCEPT_CHARS + 1], size_t *consumed, ws_span_t input,
                       const net_config_t *config);

/* Check a borrowed response against the required key. Write the header length to consumed.
 * Return WS_MORE for incomplete input or WS_INVALID on rejection. */
ws_status_t ws_response(size_t *consumed, ws_span_t input, const char *accept);

/* Decode one borrowed frame into required reassembly storage and a required result.
 * WS_MORE consumes nothing. WS_INVALID rejects a malformed frame. */
ws_status_t ws_frame(ws_message_t *message, ws_result_t *out, ws_span_t input, bool masked);

/* Encode a borrowed payload into required WS_FRAME_BYTES storage. NULL mask means server. */
size_t ws_write(uint8_t *out, uint8_t opcode, ws_span_t payload, const uint8_t *mask);

#endif /* NN_WS_H */
