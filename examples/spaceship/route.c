#include "route.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    ROUTE_LINE_BYTES = 192,
    ROUTE_MAX_LINES = 4096
};

/* Read a terminated physical line, including an unterminated final record. */
static spaceship_route_status_t route_read_line(char *text, FILE *file);

/* Load exactly one course of gates, counting comment and blank lines for diagnostics. */
static spaceship_route_status_t route_read_stream(spaceship_route_t *route, size_t *line,
                                                  FILE *file);

/* Consume a whitespace-delimited token in place. A missing token gives NULL. */
static char *route_word(char **cursor);

/* Read one complete, finite coordinate. */
static bool route_coordinate(float *out, char **cursor);

/* Append a gate only if its center is reachable and lies beyond the preceding gate. */
static spaceship_route_status_t route_append(spaceship_route_t *route, size_t *count, char *text);

spaceship_route_status_t spaceship_route_load(spaceship_route_t *out, size_t *line,
                                              const char *path)
{
    if (!out || !line || !path)
        return ROUTE_ERR_ARG;
    *line = 0;
    FILE *file = fopen(path, "rb");
    if (!file)
        return ROUTE_ERR_IO;
    spaceship_route_t candidate = {0};
    spaceship_route_status_t status = route_read_stream(&candidate, line, file);
    if (fclose(file) != 0)
        return ROUTE_ERR_IO;
    if (status == ROUTE_OK) {
        *out = candidate;
        *line = 0;
    }
    return status;
}

const char *spaceship_route_message(spaceship_route_status_t status)
{
    static const char *const messages[] = {
        [ROUTE_OK] = "ok",
        [ROUTE_ERR_ARG] = "invalid route loader argument",
        [ROUTE_ERR_IO] = "cannot read route file",
        [ROUTE_ERR_RECORD] = "unknown route record",
        [ROUTE_ERR_FIELDS] = "expected a gate in bounds and in flight order",
        [ROUTE_ERR_LIMIT] = "route capacity exceeded",
        [ROUTE_ERR_INCOMPLETE] = "route is missing gates"
    };
    if ((size_t)status >= sizeof(messages) / sizeof(messages[0]))
        return "unknown route error";
    return messages[status];
}

static spaceship_route_status_t route_read_line(char *text, FILE *file)
{
    assert(text && file);
    for (size_t i = 0; i < ROUTE_LINE_BYTES; ++i) {
        int byte = fgetc(file);
        if (byte == EOF || byte == '\n') {
            text[i] = '\0';
            return ferror(file) ? ROUTE_ERR_IO : ROUTE_OK;
        }
        if (byte == 0)
            return ROUTE_ERR_FIELDS;
        text[i] = (char)byte;
    }
    return ROUTE_ERR_LIMIT;
}

static spaceship_route_status_t route_read_stream(spaceship_route_t *route, size_t *line,
                                                  FILE *file)
{
    assert(route && line && file);
    size_t count = 0;
    for (*line = 1; *line <= ROUTE_MAX_LINES; ++*line) {
        char text[ROUTE_LINE_BYTES];
        spaceship_route_status_t status = route_read_line(text, file);
        if (status != ROUTE_OK)
            return status;
        if (feof(file) && !text[0])
            break;
        status = route_append(route, &count, text);
        if (status != ROUTE_OK)
            return status;
    }
    if (*line > ROUTE_MAX_LINES && fgetc(file) != EOF)
        return ROUTE_ERR_LIMIT;
    if (ferror(file))
        return ROUTE_ERR_IO;
    return count == SPACESHIP_GATE_COUNT ? ROUTE_OK : ROUTE_ERR_INCOMPLETE;
}

static char *route_word(char **cursor)
{
    static const char space[] = " \t\r\v\f";
    assert(cursor && *cursor);
    char *start = *cursor + strspn(*cursor, space);
    if (!*start)
        return NULL;
    char *end = start + strcspn(start, space);
    *cursor = *end ? end + 1 : end;
    *end = '\0';
    return start;
}

static bool route_coordinate(float *out, char **cursor)
{
    assert(out && cursor);
    char *word = route_word(cursor);
    if (!word)
        return false;
    char *end = NULL;
    errno = 0;
    float value = strtof(word, &end);
    if (end == word || *end || errno == ERANGE || !isfinite(value))
        return false;
    *out = value;
    return true;
}

static spaceship_route_status_t route_append(spaceship_route_t *route, size_t *count, char *text)
{
    assert(route && count && text);
    text[strcspn(text, "#")] = '\0';
    char *record = route_word(&text);
    if (!record)
        return ROUTE_OK;
    if (strcmp(record, "gate") != 0)
        return ROUTE_ERR_RECORD;
    if (*count == SPACESHIP_GATE_COUNT)
        return ROUTE_ERR_LIMIT;
    vec3_t gate;
    if (!route_coordinate(&gate.x, &text) || !route_coordinate(&gate.y, &text) ||
        !route_coordinate(&gate.z, &text) || route_word(&text))
        return ROUTE_ERR_FIELDS;
    float previous_z = *count ? route->gates[*count - 1].z : 0;
    if (fabsf(gate.x) > SPACESHIP_EDGE_M || gate.y < SPACESHIP_LOW_M ||
        gate.y > SPACESHIP_HIGH_M || gate.z < -SPACESHIP_EDGE_M || gate.z >= previous_z)
        return ROUTE_ERR_FIELDS;
    route->gates[*count] = gate;
    ++*count;
    return ROUTE_OK;
}
