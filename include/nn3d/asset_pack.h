#ifndef NN_ASSET_PACK_H
#define NN_ASSET_PACK_H

#include <stddef.h>

enum {
    ASSET_PACK_KEY_BYTES = 64,
    ASSET_PACK_MAX_ENTRIES = 256,
    ASSET_PACK_MAX_ENTRY_BYTES = 16 * 1024 * 1024,
    ASSET_PACK_MAX_BYTES = 64 * 1024 * 1024
};

typedef enum {
    ASSET_PACK_OK = 0,
    ASSET_PACK_ERR_ARG,
    ASSET_PACK_ERR_IO,
    ASSET_PACK_ERR_FORMAT,
    ASSET_PACK_ERR_LIMIT,
    ASSET_PACK_ERR_ALLOC,
    ASSET_PACK_ERR_MISSING
} asset_pack_status_t;

typedef struct asset_pack asset_pack_t;

/* One-based index record, or zero for a file-level error. The field is a static
 * string, or NULL on success. The caller never frees the field. */
typedef struct {
    size_t record;
    const char *field;
} asset_pack_error_t;

/* Open a local or virtual filesystem shard, keeping only its index in memory.
 * Do not replace or modify the file while it is open. Release with destroy.
 * On failure, a valid *out is NULL. Returns ASSET_PACK_ERR_ARG for invalid
 * arguments, ASSET_PACK_ERR_ALLOC on allocation failure, ASSET_PACK_ERR_IO
 * on file errors, ASSET_PACK_ERR_FORMAT for malformed data or wrong version,
 * or ASSET_PACK_ERR_LIMIT when a file, entry size, or count is out of bounds. */
asset_pack_status_t asset_pack_create(asset_pack_t **out, const char *path);

/* Same ownership and status codes as asset_pack_create. If error is non-NULL,
 * report where validation stopped without borrowing the path or the file. */
asset_pack_status_t asset_pack_create_detailed(asset_pack_t **out, asset_pack_error_t *error,
                                              const char *path);

/* Return the stored byte size of a named entry. Keys are case-sensitive.
 * A valid output receives zero on failure. Returns ASSET_PACK_ERR_ARG for
 * invalid arguments or ASSET_PACK_ERR_MISSING if the key is absent. */
asset_pack_status_t asset_pack_size(const asset_pack_t *pack, size_t *size, const char *key);

/* Read just one entry into caller storage. Short buffers stay unchanged.
 * On I/O error the caller must discard all bytes in the buffer.
 * Calls using the same open pack must be serialized.
 * Returns ASSET_PACK_ERR_ARG for invalid arguments, ASSET_PACK_ERR_MISSING
 * if the key is absent, ASSET_PACK_ERR_LIMIT for a short buffer, or
 * ASSET_PACK_ERR_IO on failed seek or read. */
asset_pack_status_t asset_pack_read(asset_pack_t *pack, void *out, size_t capacity,
                                    const char *key);

/* Close the file and release the index. NULL is allowed. */
void asset_pack_destroy(asset_pack_t *pack);

#endif /* NN_ASSET_PACK_H */
