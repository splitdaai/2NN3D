#ifndef NN_HOST_H
#define NN_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    HOST_OK = 0,
    HOST_ERR_ARG = -1,
    HOST_ERR_LIMIT = -2,
    HOST_ERR_IO = -3,
    HOST_ERR_EXISTS = -4
} host_status_t;

/* Directory the program was started from, ending in a separator, so a
 * game finds the files shipped beside it without a compiled-in path.
 * Borrowed and valid for the life of the process. "" when unknown. */
const char *host_base_path(void);

/* Monotonic nanoseconds since the platform started. */
uint64_t host_ticks_ns(void);

/* True for native user files. The web build keeps files only for this page's
 * lifetime. Check before promising a setting or record will survive a restart. */
bool host_storage_persistent(void);

/* Create the per-user directory named by two stable, non-empty UTF-8 names.
 * Copy its path, including a trailing separator and terminator, to out.
 * Use path_join with a game-owned filename. A short buffer remains unchanged. */
host_status_t host_user_path(char *out, size_t capacity, const char *organization,
                             const char *application);

/* Read a complete binary file from a trusted UTF-8 path. A missing or empty file
 * returns HOST_OK with zero bytes. No terminator is added. On I/O or capacity
 * failure, size is zero and the caller must discard any bytes in the buffer. */
host_status_t host_read_file(void *out, size_t *size, size_t capacity, const char *path);

/* Replace a complete file by renaming a closed sibling temporary file. Any
 * failure before replacement leaves the original intact. This is not a power-loss
 * durability guarantee. data may be NULL for an empty file. */
host_status_t host_write_file(const char *path, const void *data, size_t size);

#endif /* NN_HOST_H */
