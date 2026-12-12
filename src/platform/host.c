/* host.c: owns the process services a game needs from the platform. */

#include <SDL3/SDL.h>
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "host_internal.h"

enum { HOST_TEMP_ATTEMPTS = 8, HOST_TEMP_BYTES = sizeof(".tmp00000000") };

/* Check for a single component before letting SDL create directories. */
static bool host_is_name(const char *name);
/* Convert C runtime errors at open. Missing input yields HOST_OK and a NULL stream. */
static host_status_t host_open(FILE **out, const char *path, bool write);
/* Count the directory prefix, including its last separator. */
static size_t host_directory_bytes(const char *path);
/* Write a distinct sibling leaf in HOST_TEMP_BYTES, or report a name collision. */
static host_status_t host_sibling_name(char *name, char first, uint32_t token, size_t limit);
/* Try exclusive creation, shortening on a non-collision error when the leaf is short. */
static host_status_t host_open_sibling(FILE **out, char *temporary, size_t directory,
                                       const char *leaf);
/* Return the open stream and its allocated sibling path together or neither. */
static host_status_t host_temporary(host_stage_t *stage, FILE **out, const char *path);
/* Release the allocated path, deleting the sibling unless the rename consumed it. */
static host_status_t host_release(host_stage_t *stage, bool committed);

const char *host_base_path(void)
{
    const char *path = SDL_GetBasePath();

    if (path == NULL)
        return "";
    return path;
}

uint64_t host_ticks_ns(void)
{
    return (uint64_t)SDL_GetTicksNS();
}

bool host_storage_persistent(void)
{
#ifdef __EMSCRIPTEN__
    /* The default filesystem is MEMFS. No IndexedDB mount or sync is configured. */
    return false;
#else
    return true;
#endif
}

host_status_t host_user_path(char *out, size_t capacity, const char *organization,
                             const char *application)
{
    if (!out || !host_is_name(organization) || !host_is_name(application))
        return HOST_ERR_ARG;
    char *path = SDL_GetPrefPath(organization, application);
    if (!path)
        return HOST_ERR_IO;
    size_t bytes = strlen(path) + 1;
    if (bytes <= capacity)
        memcpy(out, path, bytes);
    SDL_free(path);
    return bytes <= capacity ? HOST_OK : HOST_ERR_LIMIT;
}

host_status_t host_read_file(void *out, size_t *size, size_t capacity, const char *path)
{
    if (!path || !*path || !out || !size)
        return HOST_ERR_ARG;
    *size = 0;
    FILE *file = NULL;
    host_status_t status = host_open(&file, path, false);
    if (status != HOST_OK || !file)
        return status;

    size_t bytes = fread(out, 1, capacity, file);
    bool extra = bytes == capacity && fgetc(file) != EOF;
    bool failed = ferror(file) != 0;
    if (fclose(file) != 0 || failed)
        return HOST_ERR_IO;
    if (extra)
        return HOST_ERR_LIMIT;
    *size = bytes;
    return HOST_OK;
}

host_status_t host_write_file(const char *path, const void *data, size_t size)
{
    host_stage_t stage = {0};
    host_status_t status = host_stage_file(&stage, path, data, size);
    if (status != HOST_OK)
        return status;
    return host_finish_file(&stage, path);
}

host_status_t host_stage_file(host_stage_t *stage, const char *path, const void *data, size_t size)
{
    if (!stage || !path || !*path || (!data && size))
        return HOST_ERR_ARG;
    FILE *file = NULL;
    host_status_t status = host_temporary(stage, &file, path);
    if (status != HOST_OK)
        return status;
    assert(file && stage->path);
    bool wrote = !size || (fwrite(data, 1, size, file) == size && !ferror(file));
    bool closed = fclose(file) == 0;
    if (!wrote || !closed)
        return host_release(stage, false);
    return HOST_OK;
}

host_status_t host_finish_file(host_stage_t *stage, const char *path)
{
    if (!stage || !stage->path || !path || !*path)
        return HOST_ERR_ARG;
    bool committed = SDL_RenamePath(stage->path, path);
    return host_release(stage, committed);
}

static bool host_is_name(const char *name)
{
    if (!name || !*name || strpbrk(name, "/\\:"))
        return false;
    size_t length = strlen(name);
    assert(length > 0);
    char last = name[length - 1];
    return last != '.' && last != ' ';
}

static host_status_t host_open(FILE **out, const char *path, bool write)
{
    assert(out && path && *path);
#ifdef _WIN32
    /* SDL paths are UTF-8 even when the C runtime uses another code page. */
    wchar_t *wide = (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", path, strlen(path) + 1);
    if (!wide)
        return HOST_ERR_IO;
    errno = 0;
    *out = _wfopen(wide, write ? L"wbx" : L"rb");
    int32_t error = errno;
    SDL_free(wide);
#else
    errno = 0;
    *out = fopen(path, write ? "wbx" : "rb");
    int32_t error = errno;
#endif
    if (*out || (!write && error == ENOENT))
        return HOST_OK;
    return write && error == EEXIST ? HOST_ERR_EXISTS : HOST_ERR_IO;
}

static size_t host_directory_bytes(const char *path)
{
    assert(path && *path);
#ifdef _WIN32
    static const char separators[] = "/\\:";
#else
    static const char separators[] = "/";
#endif
    size_t directory = 0;
    for (size_t i = 0; path[i]; ++i)
        if (strchr(separators, path[i]))
            directory = i + 1;
    return directory;
}

static host_status_t host_sibling_name(char *name, char first, uint32_t token, size_t limit)
{
    assert(name && limit < HOST_TEMP_BYTES - 1);
    /* Never open even a missing destination as its own staging file. */
    if (limit == 1) {
        static const char marks[] = "!@#$%&+,-=^_~";
        name[0] = marks[token % (sizeof(marks) - 1)];
        name[1] = 0;
        return name[0] == first ? HOST_ERR_EXISTS : HOST_OK;
    }
    char marker = first == '.' ? '_' : '.';
    int32_t n = SDL_snprintf(name, HOST_TEMP_BYTES, "%ctmp%08" PRIx32, marker, token);
    if (n != HOST_TEMP_BYTES - 1)
        return HOST_ERR_IO;
    /* Retain the marker, low digits and terminator when the full name won't fit. */
    if (limit)
        memmove(name + 1, name + HOST_TEMP_BYTES - limit, limit);
    assert(name[0] != first);
    return HOST_OK;
}

static host_status_t host_open_sibling(FILE **out, char *temporary, size_t directory,
                                       const char *leaf)
{
    assert(out && temporary && leaf);
    size_t limit = 0;
    uint32_t seed = (uint32_t)SDL_GetTicksNS();
    for (uint32_t i = 0; i < HOST_TEMP_ATTEMPTS; ++i) {
        host_status_t status = host_sibling_name(temporary + directory, *leaf, seed + i, limit);
        if (status == HOST_OK)
            status = host_open(out, temporary, true);
        if (status == HOST_ERR_EXISTS)
            continue;
        if (status == HOST_OK || limit)
            return status;
        limit = SDL_utf8strlen(leaf);
        if (!limit || limit >= HOST_TEMP_BYTES - 1)
            return status;
    }
    return HOST_ERR_IO;
}

static host_status_t host_temporary(host_stage_t *stage, FILE **out, const char *path)
{
    assert(stage && out && path && *path);
    size_t directory = host_directory_bytes(path);
    if (directory > SIZE_MAX - HOST_TEMP_BYTES)
        return HOST_ERR_LIMIT;
    char *sibling = SDL_malloc(directory + HOST_TEMP_BYTES);
    if (!sibling)
        return HOST_ERR_IO;
    memcpy(sibling, path, directory);
    host_status_t status = host_open_sibling(out, sibling, directory, path + directory);
    if (status != HOST_OK) {
        SDL_free(sibling);
        return status;
    }
    assert(*out && strcmp(sibling, path) != 0);
    stage->path = sibling;
    return HOST_OK;
}

static host_status_t host_release(host_stage_t *stage, bool committed)
{
    assert(stage && stage->path);
    if (!committed)
        SDL_RemovePath(stage->path);
    SDL_free(stage->path);
    stage->path = NULL;
    return committed ? HOST_OK : HOST_ERR_IO;
}
