/* Exercise the public in-memory readers. No transport or simulator is needed. */
#include <stdlib.h>
#include <string.h>

#include "nn3d/fragment.h"
#include "nn3d/handshake.h"
#include "nn3d/packet_codec.h"

enum { EXPIRY_MS = 1000 };
static const packet_identity_t ID = {.protocol = 0x12345678, .salt = 0x76543210, .version = 7};

/* Only the caller's data buffer is reused. No receiver state crosses inputs. */
static uint8_t storage[FRAGMENT_MAX_BYTES];

/* A canonical data or control frame must encode back to its exact input. */
static void packet_check_frame(const uint8_t *data, size_t size);
/* Exercise partial, complete and duplicate fragments over bounded receiver storage. */
static void packet_check_fragment(const uint8_t *data, size_t size);

/* libFuzzer owns this entry point. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    packet_check_frame(data, size);
    packet_check_fragment(data, size);
    packet_stream_t stream = packet_reader(data, size);
    uint32_t number = 0;
    (void)packet_varuint(&stream, &number);
    stream = packet_reader(data, size);
    vec3_t direction = {0};
    quat_t orientation = {0};
    (void)packet_unit_vector(&stream, &direction);
    (void)packet_quaternion(&stream, &orientation);
    stream = packet_reader(data, size);
    (void)packet_quaternion(&stream, &orientation);
    return 0;
}

static void packet_check_frame(const uint8_t *data, size_t size)
{
    uint8_t wire[PACKET_BYTES] = {0};
    packet_stream_t reader = packet_reader(data, size);
    packet_stream_t writer = packet_writer(wire, sizeof(wire));
    packet_message_t message = {0};
    packet_ack_t ack = {0};
    if (packet_frame(&reader, &message, &ack, ID) == PACKET_OK) {
        if (packet_frame(&writer, &message, &ack, ID) != PACKET_OK ||
            writer.position / PACKET_BYTE_BITS != size || memcmp(data, wire, size) != 0)
            abort();
        packet_check_fragment(message.data, message.size);
    }
    handshake_message_t control = {0};
    reader = packet_reader(data, size);
    writer = packet_writer(wire, sizeof(wire));
    if (handshake_message(&reader, &control) == HANDSHAKE_OK &&
        (handshake_message(&writer, &control) != HANDSHAKE_OK ||
         writer.position / PACKET_BYTE_BITS != size ||
         memcmp(data, wire, size) != 0))
        abort();
}

static void packet_check_fragment(const uint8_t *data, size_t size)
{
    fragment_rx_t rx = {0};
    if (fragment_init(&rx, storage, sizeof(storage), EXPIRY_MS) != FRAGMENT_OK)
        abort();
    fragment_status_t status = fragment_receive(&rx, data, size, 0);
    if (status == FRAGMENT_OK || status == FRAGMENT_COMPLETE) {
        if (rx.size > sizeof(storage) || rx.received > rx.size ||
            fragment_receive(&rx, data, size, 1) != FRAGMENT_IGNORED ||
            fragment_expire(&rx, EXPIRY_MS) != (status == FRAGMENT_OK))
            abort();
    }
}
