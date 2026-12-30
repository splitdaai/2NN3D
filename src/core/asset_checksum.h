#ifndef NN_ASSET_CHECKSUM_H
#define NN_ASSET_CHECKSUM_H

#include <stddef.h>
#include <stdint.h>

/* Accumulate Adler-32 over borrowed bytes. Start with one, then pass the prior sum. */
uint32_t asset_adler(uint32_t sum, const void *bytes, size_t length);

#endif /* NN_ASSET_CHECKSUM_H */
