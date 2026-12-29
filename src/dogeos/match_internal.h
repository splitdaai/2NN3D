#ifndef NN_MATCH_INTERNAL_H
#define NN_MATCH_INTERNAL_H

#include <string.h>

#include "nn3d/dogeos_match.h"

#define MATCH_SYMBOLS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-"

/* Match names and opaque tokens must fit the service's JSON-safe alphabet. */
static inline bool match_name(const char *name);
/* Only accept a fixed-length base64url pass, server credential or player ID. */
static inline bool match_key(const char *key);

/* Clear temporary credentials before releasing their storage. */
static inline void match_clear(void *memory, size_t size);

static inline bool match_name(const char *name)
{
    return name && *name && strlen(name) <= DOGEOS_MATCH_MAX &&
           strspn(name, MATCH_SYMBOLS) == strlen(name);
}

static inline bool match_key(const char *key)
{
    return key && strlen(key) == DOGEOS_PASS_CHARS &&
           strspn(key, MATCH_SYMBOLS) == DOGEOS_PASS_CHARS;
}

static inline void match_clear(void *memory, size_t size)
{
    volatile unsigned char *bytes = memory;
    for (size_t i = 0; i < size; i++)
        bytes[i] = 0;
}

#endif /* NN_MATCH_INTERNAL_H */
