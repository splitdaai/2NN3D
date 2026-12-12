#ifndef NN_SNAPSHOT_WIRE_H
#define NN_SNAPSHOT_WIRE_H

#include <stdint.h>

/* Internal fixed-width fields shared by snapshot framing and typed records.
 * The caller supplies a complete field. Addresses need no alignment. */

/* Decode two little-endian bytes. */
uint16_t snapshot_read16(const uint8_t *src);

/* Decode four little-endian bytes. */
uint32_t snapshot_read32(const uint8_t *src);

/* Store two little-endian bytes. */
void snapshot_write16(uint8_t *dst, uint16_t value);

/* Store four little-endian bytes. */
void snapshot_write32(uint8_t *dst, uint32_t value);

#endif
