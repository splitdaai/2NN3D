#ifndef NN_UTF8_H
#define NN_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Check exactly size borrowed bytes for well-formed UTF-8, including ASCII controls.
 * No terminator is needed. NULL is permitted only for an empty span. */
bool utf8_is_valid(const uint8_t *bytes, size_t size);

#endif /* NN_UTF8_H */
