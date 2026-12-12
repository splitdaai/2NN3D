/* Two native processes share the fixture. A web test runs both phases in one session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_internal.h"
#include "nn3d/path.h"
#include "nn3d/settings.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "storage:%d: %s\n", __LINE__, #expr);                                  \
            exit(EXIT_FAILURE);                                                                    \
        }                                                                                          \
    } while (0)

enum {
    STORAGE_REQUIRED_ARGS = 2,
    STORAGE_WITH_DIRECTORY = 3,
    STORAGE_TEXT_BYTES = 128,
    STORAGE_ACTION_BYTES = 16
};

static const uint8_t original[] = {0, 13, 10, 26, 255, 0};
static const uint8_t replacement[] = {3, 2, 1};
static const char storage_name[] = "storage-\xc3\xa9.bin";

/* Check the host directory contract or use an explicit test directory. */
static const char *storage_directory(char *root, int32_t argc, char **argv);
/* Exercise the native write or read phase, or both in one web session. */
static void storage_check_binary(const char *directory, bool write_first, bool session);
/* Verify the exact length and binary contents of an existing file. */
static void storage_check_file(const char *path, const uint8_t *expected, size_t size);
/* Observe both files after close, then force a real rename failure. */
static void storage_check_interruption(const char *directory, const char *path);
/* Read the previous process's settings and check rollback on a corrupt replacement. */
static void storage_check_settings(const char *directory, bool write_first, bool session);

int main(int argc, char **argv)
{
    CHECK(argc == STORAGE_REQUIRED_ARGS || argc == STORAGE_WITH_DIRECTORY);
    bool session = strcmp(argv[1], "session") == 0;
    bool write_first = strcmp(argv[1], "write") == 0;
    CHECK(session || write_first || !strcmp(argv[1], "read"));
    CHECK(host_storage_persistent() != session);

    char root[PATH_BYTES] = {0};
    const char *directory = storage_directory(root, argc, argv);
    storage_check_binary(directory, write_first, session);
    storage_check_settings(directory, write_first, session);
    puts(session ? "Session-only storage" : "Native filesystem storage");
    return EXIT_SUCCESS;
}

static const char *storage_directory(char *root, int32_t argc, char **argv)
{
    CHECK(host_user_path(root, PATH_BYTES, "..", "Storage") == HOST_ERR_ARG);
    CHECK(host_user_path(root, PATH_BYTES, "NN3D", "a/b") == HOST_ERR_ARG);
    if (argc == STORAGE_WITH_DIRECTORY)
        return argv[STORAGE_REQUIRED_ARGS];
    root[0] = '!';
    CHECK(host_user_path(root, 1, "NN3D", "Storage Test") == HOST_ERR_LIMIT);
    CHECK(root[0] == '!');
    CHECK(host_user_path(root, PATH_BYTES, "NN3D", "Storage Test") == HOST_OK);
    size_t n = strlen(root);
    CHECK(n && (root[n - 1] == '/' || root[n - 1] == '\\'));
    return root;
}

static void storage_check_binary(const char *directory, bool write_first, bool session)
{
    char path[PATH_BYTES] = {0};
    char missing[PATH_BYTES] = {0};
    CHECK(path_join(path, sizeof(path), directory, storage_name) == PATH_OK);
    CHECK(path_join(missing, sizeof(missing), directory, "never-written.bin") == PATH_OK);
    uint8_t tiny[] = {1, 2};
    size_t bytes = 1;
    CHECK(host_read_file(tiny, &bytes, sizeof(tiny), missing) == HOST_OK && bytes == 0);
    CHECK(host_write_file(path, NULL, 1) == HOST_ERR_ARG);

    if (session || write_first) {
        CHECK(host_write_file(path, original, sizeof(original)) == HOST_OK);
        storage_check_file(path, original, sizeof(original));
        puts("Wrote and read binary data");
    }
    if (write_first)
        return;
    storage_check_file(path, original, sizeof(original));
    CHECK(host_read_file(tiny, &bytes, 1, path) == HOST_ERR_LIMIT);
    CHECK(bytes == 0 && tiny[1] == 2);
    storage_check_interruption(directory, path);
    CHECK(host_write_file(path, replacement, sizeof(replacement)) == HOST_OK);
    storage_check_file(path, replacement, sizeof(replacement));
    CHECK(host_write_file(path, NULL, 0) == HOST_OK);
    storage_check_file(path, replacement, 0);
    puts("Read previous data, preserved it on interruption, replaced and emptied the file");
}

static void storage_check_file(const char *path, const uint8_t *expected, size_t size)
{
    uint8_t buffer[sizeof(original)] = {0};
    size_t bytes = 1;
    CHECK(size <= sizeof(buffer));
    CHECK(host_read_file(buffer, &bytes, size, path) == HOST_OK);
    CHECK(bytes == size && !memcmp(buffer, expected, size));
}

static void storage_check_interruption(const char *directory, const char *path)
{
    host_stage_t stage = {0};
    CHECK(host_stage_file(&stage, path, replacement, sizeof(replacement)) == HOST_OK);
    size_t prefix = strlen(path) - (sizeof(storage_name) - 1);
    CHECK(!strncmp(stage.path, path, prefix) && strlen(stage.path) <= strlen(path));
    storage_check_file(stage.path, replacement, sizeof(replacement));
    storage_check_file(path, original, sizeof(original));
    char sibling[PATH_BYTES] = {0};
    CHECK(strlen(stage.path) < sizeof(sibling));
    memcpy(sibling, stage.path, strlen(stage.path) + 1);

    /* A regular file cannot replace its own parent directory. */
    CHECK(host_finish_file(&stage, directory) == HOST_ERR_IO && !stage.path);
    size_t bytes = 1;
    uint8_t buffer[sizeof(replacement)] = {0};
    CHECK(host_read_file(buffer, &bytes, sizeof(buffer), sibling) == HOST_OK && bytes == 0);
    storage_check_file(path, original, sizeof(original));
}

static void storage_check_settings(const char *directory, bool write_first, bool session)
{
    static const settings_rule_t rules[] = {{.key = "comfort"}, {.key = "bind.jump"}};
    char path[PATH_BYTES] = {0};
    char text[STORAGE_TEXT_BYTES] = {0};
    char comfort[] = "off";
    char action[STORAGE_ACTION_BYTES] = "Cl\xc3\xa9=A";
    settings_field_t fields[] = {
        {.rule = &rules[0], .value = comfort, .capacity = sizeof(comfort)},
        {.rule = &rules[1], .value = action, .capacity = sizeof(action)}
    };
    settings_schema_t schema = {.fields = fields, .count = sizeof(fields) / sizeof(fields[0])};
    size_t bytes = 0;
    size_t line = 0;
    CHECK(path_join(path, sizeof(path), directory, "settings.txt") == PATH_OK);
    if (session || write_first) {
        CHECK(settings_format(schema, text, &bytes, sizeof(text)) == SETTINGS_OK);
        CHECK(host_write_file(path, text, bytes) == HOST_OK);
    }
    if (write_first)
        return;
    memcpy(comfort, "on", sizeof("on"));
    memcpy(action, "A", sizeof("A"));
    CHECK(host_read_file(text, &bytes, sizeof(text), path) == HOST_OK);
    CHECK(settings_parse(schema, &line, text, bytes) == SETTINGS_OK);
    CHECK(!strcmp(comfort, "off") && !strcmp(action, "Cl\xc3\xa9=A"));

    const char corrupt[] = "version=1\ncomfort=on\nbind.jump=\xff\n";
    CHECK(host_write_file(path, corrupt, sizeof(corrupt) - 1) == HOST_OK);
    CHECK(host_read_file(text, &bytes, sizeof(text), path) == HOST_OK);
    CHECK(settings_parse(schema, &line, text, bytes) == SETTINGS_ERR_LINE && line == 3);
    CHECK(!strcmp(comfort, "off") && !strcmp(action, "Cl\xc3\xa9=A"));
    puts("Loaded UTF-8 settings and rejected corrupt data without partial updates");
}
