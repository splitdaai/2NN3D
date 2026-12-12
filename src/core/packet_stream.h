#ifndef NN_PACKET_STREAM_H
#define NN_PACKET_STREAM_H

#include "nn3d/packet.h"

/* Validate mode, position and the buffer required by this operation. NULL is invalid. */
bool packet_is_valid_stream(const packet_stream_t *stream);

#endif
