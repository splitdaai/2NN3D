/* Verify bounded index validation and exact keyed reads. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/core/mesh_stream_internal.h"
#include "nn3d/asset_pack.h"
#include "nn3d/path.h"
#include "test.h"

enum {
    PACK_TEST_COUNT = 8,
    PACK_TEST_HEADER_BYTES = 12,
    PACK_TEST_RECORD_BYTES = 72,
    PACK_TEST_TABLE_END = PACK_TEST_HEADER_BYTES + 2 * PACK_TEST_RECORD_BYTES,
    PACK_TEST_FIRST_KEY = PACK_TEST_HEADER_BYTES,
    PACK_TEST_SECOND_KEY = PACK_TEST_FIRST_KEY + PACK_TEST_RECORD_BYTES,
    PACK_TEST_FIRST_OFFSET = PACK_TEST_FIRST_KEY + ASSET_PACK_KEY_BYTES,
    PACK_TEST_SECOND_OFFSET = PACK_TEST_SECOND_KEY + ASSET_PACK_KEY_BYTES,
    PACK_TEST_FIRST_SIZE = PACK_TEST_FIRST_OFFSET + 4,
    PACK_TEST_SECOND_SIZE = PACK_TEST_SECOND_OFFSET + 4,
    PACK_TEST_U32_BYTES = 4,
    PACK_TEST_SHIFT_BITS = 8,
    PACK_TEST_KEY_RADIX = 16,
    PACK_TEST_MAX_INDEX = PACK_TEST_HEADER_BYTES + ASSET_PACK_MAX_ENTRIES * PACK_TEST_RECORD_BYTES
};

typedef struct {
    size_t position;
    uint8_t value;
    size_t count;
} test_pack_patch_t;

typedef struct {
    const char *name;
    asset_pack_status_t expected;
    size_t record;
    const char *field;
    size_t file_size;
    test_pack_patch_t patches[2];
} test_pack_case_t;

static const uint8_t PACK_TEST_VALID[PACK_TEST_TABLE_END + 5] = {
    'N', 'N', '3', 'D', 'P', 'K', '0', '1', 2,
    [PACK_TEST_FIRST_KEY] = 'a',
    [PACK_TEST_FIRST_OFFSET] = PACK_TEST_TABLE_END, 0, 0, 0, 2,
    [PACK_TEST_SECOND_KEY] = 'b',
    [PACK_TEST_SECOND_OFFSET] = PACK_TEST_TABLE_END + 2, 0, 0, 0, 3,
    [PACK_TEST_TABLE_END] = 'h', 'i', 'b', 'y', 'e'
};

static const test_pack_case_t PACK_TEST_REJECTS[] = {
    { "reject magic without count", ASSET_PACK_ERR_FORMAT, 0, "header", PACK_TEST_COUNT, {{0}} },
    { "reject wrong pack magic", ASSET_PACK_ERR_FORMAT, 0, "magic",
      0, {{ 0, 'X', 1 }} },
    { "reject unknown pack version", ASSET_PACK_ERR_FORMAT, 0, "magic",
      0, {{ 7, '2', 1 }} },
    { "reject truncated pack header", ASSET_PACK_ERR_FORMAT, 0, "header",
      PACK_TEST_HEADER_BYTES - 1, {{0}} },
    { "reject zero pack entries", ASSET_PACK_ERR_LIMIT, 0, "count",
      0, {{ PACK_TEST_COUNT, 0, 1 }} },
    { "reject 257 pack entries", ASSET_PACK_ERR_LIMIT, 0, "count",
      0, {{ PACK_TEST_COUNT, 1, 2 }} },
    { "reject empty pack entries", ASSET_PACK_ERR_LIMIT, 1, "size",
      0, {{ PACK_TEST_FIRST_SIZE, 0, 1 }} },
    { "reject pack entry size above 16 MiB", ASSET_PACK_ERR_LIMIT, 1, "size",
      0, {{ PACK_TEST_FIRST_SIZE + 3, 1, 1 }} },
    { "reject pack file size above 64 MiB", ASSET_PACK_ERR_LIMIT, 0, "file size",
      ASSET_PACK_MAX_BYTES + 1, {{0}} },
    /* A zero-length record would produce ERR_LIMIT if the index check read it. */
    { "reject pack index past end of file", ASSET_PACK_ERR_FORMAT, 0, "index",
      0, {{ PACK_TEST_COUNT, 3, 1 }, { PACK_TEST_FIRST_SIZE, 0, 1 }} },
    { "reject empty pack keys", ASSET_PACK_ERR_FORMAT, 1, "key",
      0, {{ PACK_TEST_FIRST_KEY, 0, 1 }} },
    { "reject unterminated pack keys", ASSET_PACK_ERR_FORMAT, 1, "key",
      0, {{ PACK_TEST_FIRST_KEY, 'a', ASSET_PACK_KEY_BYTES }} },
    { "reject spaces in pack keys", ASSET_PACK_ERR_FORMAT, 1, "key",
      0, {{ PACK_TEST_FIRST_KEY, ' ', 1 }} },
    { "reject non-printable pack keys", ASSET_PACK_ERR_FORMAT, 2, "key",
      0, {{ PACK_TEST_SECOND_KEY, 0x7f, 1 }} },
    { "reject badly padded pack keys", ASSET_PACK_ERR_FORMAT, 1, "key",
      0, {{ PACK_TEST_FIRST_KEY + 2, 'x', 1 }} },
    { "reject unsorted pack keys", ASSET_PACK_ERR_FORMAT, 2, "key",
      0, {{ PACK_TEST_SECOND_KEY, 'A', 1 }} },
    { "reject duplicate pack keys", ASSET_PACK_ERR_FORMAT, 2, "key",
      0, {{ PACK_TEST_SECOND_KEY, 'a', 1 }} },
    { "reject overlapping pack entries", ASSET_PACK_ERR_FORMAT, 2, "offset",
      0, {{ PACK_TEST_SECOND_OFFSET, PACK_TEST_TABLE_END, 1 }} },
    { "reject gaps between pack entries", ASSET_PACK_ERR_FORMAT, 2, "offset",
      0, {{ PACK_TEST_SECOND_OFFSET, PACK_TEST_TABLE_END + 3, 1 }} },
    { "reject truncated pack payload", ASSET_PACK_ERR_FORMAT, 2, "size",
      sizeof(PACK_TEST_VALID) - 1, {{0}} },
    /* Reject the first extent before attempting to validate the second record. */
    { "reject pack payload extent outside file", ASSET_PACK_ERR_FORMAT, 1, "size",
      0, {{ PACK_TEST_FIRST_SIZE, 6, 1 }, { PACK_TEST_SECOND_SIZE, 0, 1 }} },
    { "reject trailing pack bytes", ASSET_PACK_ERR_FORMAT, 0, "trailing bytes",
      sizeof(PACK_TEST_VALID) + 1, {{0}} }
};

/* A stream worker may read a single OBJ entry into its private CPU buffers. */
static void test_pack_page(const char *path);

/* Write the fixture at the requested length. Larger fixtures use sparse padding. */
static bool test_pack_write(const char *path, const uint8_t *fixture, size_t initial,
                            size_t file_size);

/* Encode a little-endian value into four required output bytes. */
static void test_pack_encode(uint8_t *out, uint32_t value);

/* Populate a full sorted index in caller storage, reserving one byte per trailing key. */
static void test_pack_max_index(uint8_t *fixture);

/* Accept all four inclusive limits in one sparse file at a required scratch path. */
static void test_pack_limits(const char *path);

/* Exercise a required scratch path after its fixture has been removed. */
static void test_pack_missing(const char *path);

/* Match a reported record against a required field name. */
static bool test_pack_is_error(asset_pack_error_t error, size_t record, const char *field);

/* Verify that the fixtures reject each invalid pack with its expected status. */
static void test_pack_rejects(const char *path);

/* Check one rejection at the required scratch path against a borrowed test case. */
static void test_pack_rejection(const char *path, const test_pack_case_t *rejected);

/* Verify that failed creation clears a nonempty output. */
static void test_pack_create_reject(asset_pack_t *pack);

/* Verify size lookup for present and missing keys. */
static void test_pack_sizes(const asset_pack_t *pack);

/* Verify that reads copy only the requested entry. */
static void test_pack_reads(asset_pack_t *pack);

/* Verify that invalid reads leave the destination intact. */
static void test_pack_read_rejects(asset_pack_t *pack);

void test_asset_pack_run(const char *dir)
{
    char path[PATH_BYTES] = {0};
    if (!test_check(test_path(path, dir, "shard.pack"), "join asset shard fixture path"))
        return;
    size_t length = sizeof(PACK_TEST_VALID);
    if (test_pack_write(path, PACK_TEST_VALID, length, length)) {
        asset_pack_t *pack = NULL;
        asset_pack_status_t opened = asset_pack_create(&pack, path);
        if (test_check(opened == ASSET_PACK_OK && pack != NULL, "open a two-entry asset shard")) {
            test_pack_create_reject(pack);
            test_pack_sizes(pack);
            test_pack_reads(pack);
            test_pack_read_rejects(pack);
        }
        asset_pack_destroy(pack);
    }
    test_pack_page(path);
    test_pack_rejects(path);
    test_pack_limits(path);
    if (test_check(remove(path) == 0, "remove shard fixture"))
        test_pack_missing(path);
}

static bool test_pack_write(const char *path, const uint8_t *fixture, size_t initial,
                            size_t file_size)
{
    assert(path && fixture && initial > 0);
    FILE *file = fopen(path, "wb");
    if (!test_check(file != NULL, "create shard fixture"))
        return false;
    if (initial > file_size)
        initial = file_size;
    bool written = fwrite(fixture, 1, initial, file) == initial;
    if (written && file_size > initial)
        written = fseek(file, (long)file_size - 1, SEEK_SET) == 0 && fputc(0, file) != EOF;
    bool closed = fclose(file) == 0;
    return test_check(written && closed, "write shard fixture");
}

static void test_pack_encode(uint8_t *out, uint32_t value)
{
    assert(out);
    for (size_t i = 0; i < PACK_TEST_U32_BYTES; i++) {
        out[i] = (uint8_t)(value >> (i * PACK_TEST_SHIFT_BITS));
    }
}

static void test_pack_max_index(uint8_t *fixture)
{
    assert(fixture);
    memcpy(fixture, PACK_TEST_VALID, PACK_TEST_COUNT);
    test_pack_encode(fixture + PACK_TEST_COUNT, ASSET_PACK_MAX_ENTRIES);
    uint32_t offset = PACK_TEST_MAX_INDEX;
    for (uint32_t i = 0; i < ASSET_PACK_MAX_ENTRIES; i++) {
        uint8_t *record = fixture + PACK_TEST_HEADER_BYTES + i * PACK_TEST_RECORD_BYTES;
        uint32_t remaining = ASSET_PACK_MAX_ENTRIES - i - 1;
        uint32_t available = ASSET_PACK_MAX_BYTES - offset - remaining;
        uint32_t size = available < ASSET_PACK_MAX_ENTRY_BYTES
            ? available : ASSET_PACK_MAX_ENTRY_BYTES;
        record[0] = (uint8_t)('A' + i / PACK_TEST_KEY_RADIX);
        record[1] = (uint8_t)('A' + i % PACK_TEST_KEY_RADIX);
        test_pack_encode(record + ASSET_PACK_KEY_BYTES, offset);
        test_pack_encode(record + ASSET_PACK_KEY_BYTES + PACK_TEST_U32_BYTES, size);
        offset += size;
    }
    memcpy(fixture + PACK_TEST_MAX_INDEX - PACK_TEST_RECORD_BYTES, "~", sizeof("~"));
    assert(offset == ASSET_PACK_MAX_BYTES);
}

static void test_pack_limits(const char *path)
{
    uint8_t fixture[PACK_TEST_MAX_INDEX] = {0};
    test_pack_max_index(fixture);
    if (!test_pack_write(path, fixture, sizeof(fixture), ASSET_PACK_MAX_BYTES))
        return;
    asset_pack_t *pack = NULL;
    asset_pack_error_t error = {.record = 1, .field = "old"};
    asset_pack_status_t status = asset_pack_create_detailed(&pack, &error, path);
    if (!test_check(status == ASSET_PACK_OK && pack, "accept 256 records in exactly 64 MiB"))
        return;
    test_check(!error.record && !error.field, "successful open clears the diagnostic");
    size_t size = 0;
    test_check(asset_pack_size(pack, &size, "AA") == ASSET_PACK_OK &&
               size == ASSET_PACK_MAX_ENTRY_BYTES, "accept a 16 MiB entry");
    uint8_t last = 1;
    test_check(asset_pack_read(pack, &last, 1, "~") == ASSET_PACK_OK && last == 0,
               "read the highest printable key at the last byte");
    asset_pack_destroy(pack);
}

static void test_pack_missing(const char *path)
{
    assert(path);
    asset_pack_t *pack = NULL;
    asset_pack_error_t error = {.record = 1};
    asset_pack_status_t status = asset_pack_create_detailed(&pack, &error, path);
    test_check(status == ASSET_PACK_ERR_IO && !pack && test_pack_is_error(error, 0, "file"),
               "identify a missing file before reading the index");
    error = (asset_pack_error_t){.record = 1};
    status = asset_pack_create_detailed(NULL, &error, path);
    test_check(status == ASSET_PACK_ERR_ARG && test_pack_is_error(error, 0, "out"),
               "reject null pack output");
}

static bool test_pack_is_error(asset_pack_error_t error, size_t record, const char *field)
{
    assert(field);
    return error.record == record && error.field && strcmp(error.field, field) == 0;
}

static void test_pack_rejects(const char *path)
{
    for (size_t i = 0; i < sizeof(PACK_TEST_REJECTS) / sizeof(PACK_TEST_REJECTS[0]); i++) {
        test_pack_rejection(path, &PACK_TEST_REJECTS[i]);
    }
}

static void test_pack_rejection(const char *path, const test_pack_case_t *rejected)
{
    assert(path && rejected);
    uint8_t fixture[sizeof(PACK_TEST_VALID)] = {0};
    memcpy(fixture, PACK_TEST_VALID, sizeof(fixture));
    for (size_t j = 0; j < sizeof(rejected->patches) / sizeof(rejected->patches[0]); j++) {
        const test_pack_patch_t *patch = &rejected->patches[j];
        assert(patch->position + patch->count <= sizeof(fixture));
        memset(fixture + patch->position, patch->value, patch->count);
    }
    size_t length = rejected->file_size ? rejected->file_size : sizeof(fixture);
    if (!test_pack_write(path, fixture, sizeof(fixture), length))
        return;
    asset_pack_t *pack = NULL;
    asset_pack_error_t error = {0};
    asset_pack_status_t status = asset_pack_create_detailed(&pack, &error, path);
    test_check(status == rejected->expected && !pack &&
               test_pack_is_error(error, rejected->record, rejected->field), rejected->name);
    asset_pack_destroy(pack);
}

static void test_pack_create_reject(asset_pack_t *pack)
{
    assert(pack);
    const char *paths[] = {NULL, ""};
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        asset_pack_t *failed = pack;
        asset_pack_error_t error = {.record = 1};
        asset_pack_status_t status = asset_pack_create_detailed(&failed, &error, paths[i]);
        test_check(status == ASSET_PACK_ERR_ARG && !failed && test_pack_is_error(error, 0, "path"),
                   paths[i] ? "report an empty path" : "report a null path");
    }
}

static void test_pack_sizes(const asset_pack_t *pack)
{
    size_t size = 0;
    test_check(asset_pack_size(pack, &size, "b") == ASSET_PACK_OK && size == 3,
               "report encoded entry length");
    test_check(asset_pack_size(pack, &size, "missing") == ASSET_PACK_ERR_MISSING && size == 0,
               "missing entry returns zero size");
    size = 3;
    test_check(asset_pack_size(pack, &size, "") == ASSET_PACK_ERR_ARG && size == 0,
               "invalid size lookups return zero");
}

static void test_pack_reads(asset_pack_t *pack)
{
    uint8_t out[4] = { 'x', 'x', 'x', 'x' };
    test_check(asset_pack_read(pack, out, 3, "b") == ASSET_PACK_OK &&
               memcmp(out, "byex", sizeof(out)) == 0, "read exact capacity of selected payload");
    test_check(asset_pack_read(pack, out, sizeof(out), "a") == ASSET_PACK_OK &&
               memcmp(out, "hiex", sizeof(out)) == 0, "seek backward to another payload");
}

static void test_pack_read_rejects(asset_pack_t *pack)
{
    uint8_t out[4] = { 'x', 'x', 'x', 'x' };
    test_check(asset_pack_read(pack, out, 2, "b") == ASSET_PACK_ERR_LIMIT &&
               memcmp(out, "xxxx", sizeof(out)) == 0, "short buffer remains unchanged");
    test_check(asset_pack_read(pack, out, sizeof(out), "") == ASSET_PACK_ERR_ARG &&
               memcmp(out, "xxxx", sizeof(out)) == 0, "reject empty read key");
    test_check(asset_pack_read(pack, out, sizeof(out), "missing") == ASSET_PACK_ERR_MISSING &&
               memcmp(out, "xxxx", sizeof(out)) == 0, "reject unknown read key");
}

static void test_pack_page(const char *path)
{
    static const char obj[] = "v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1\n";
    uint8_t data[PACK_TEST_TABLE_END + 2 + sizeof(obj) - 1] = {0};
    memcpy(data, PACK_TEST_VALID, sizeof(PACK_TEST_VALID));
    test_pack_encode(data + PACK_TEST_SECOND_SIZE, sizeof(obj) - 1);
    memcpy(data + PACK_TEST_TABLE_END + 2, obj, sizeof(obj) - 1);
    if (!test_pack_write(path, data, sizeof(data), sizeof(data)))
        return;
    mesh_file_t file = {.key = "b"};
    memcpy(file.path, path, strlen(path) + 1);
    mesh_cpu_t cpu = {0};
    test_check(mesh_page_read(&cpu, &file) == MESH_OK && cpu.index_count == 3 &&
               cpu.vertex_count == 3, "decode just the requested OBJ page in the pack");
    mesh_cpu_deinit(&cpu);
    file.key[0] = 'c';
    test_check(mesh_page_read(&cpu, &file) == MESH_ERR_FILE && !cpu.vertices && !cpu.indices,
               "missing packed page produces no geometry");
    mesh_cpu_deinit(&cpu);
}
