/* gate.c: ordered checkpoint discs read from text and crossed by a moving point. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/gate.h"

enum { GATE_NUMBERS = 6 };
static const float GATE_UNIT_EPS = 1e-6f;

/* A position in the text and the number of its current line. */
typedef struct {
    const char *text;
    size_t bytes;
    size_t offset;
    size_t line;
} gate_reader_t;

/* True when every component is finite. */
static bool gate_is_finite(vec3_t v);

/* Check the storage and radius that the caller supplies. */
static bool gate_is_course(const gate_course_t *course);

/* Copy the next line without its ending. Fail on a zero byte or a long line. */
static gate_status_t gate_next_line(gate_reader_t *reader, char out[GATE_LINE_BYTES + 1]);

/* Take the next word in place. Return NULL at the end of the line. */
static char *gate_word(char **cursor);

/* Parse one line. A blank line leaves out_found false. */
static gate_status_t gate_parse(gate_t *out, bool *out_found, char *line);

/* Read every line. Store gates only when out is not NULL, so that a first pass can check
 * the text before anything changes. */
static gate_status_t gate_scan(const gate_course_t *course, gate_reader_t *reader,
                               size_t *out_count, gate_t *out);

/* Read a whole file into a buffer of GATE_TEXT_BYTES + 1. */
static gate_status_t gate_load(char *buffer, size_t *out_bytes, const char *path);

/* Find where a move crosses a disc along its facing, as a share of the move in (0, 1]. */
static bool gate_cross(float *out_share, const gate_t *gate, float radius_m, gate_move_t move);

gate_status_t gate_read(gate_course_t *course, size_t *line, const char *text, size_t bytes)
{
    if (line)
        *line = 0;
    if (!gate_is_course(course) || (!text && bytes))
        return GATE_ERR_ARG;
    gate_reader_t reader = {.text = text, .bytes = bytes};
    size_t count = 0;
    gate_status_t status = gate_scan(course, &reader, &count, NULL);
    if (status != GATE_OK) {
        if (line)
            *line = reader.line;
        return status;
    }
    reader = (gate_reader_t){.text = text, .bytes = bytes};
    status = gate_scan(course, &reader, &count, course->gates);
    assert(status == GATE_OK);
    course->count = count;
    return status;
}

gate_status_t gate_read_file(gate_course_t *course, size_t *line, const char *path)
{
    if (line)
        *line = 0;
    if (!gate_is_course(course) || !path)
        return GATE_ERR_ARG;
    char *text = malloc((size_t)GATE_TEXT_BYTES + 1);
    if (!text)
        return GATE_ERR_IO;
    size_t bytes = 0;
    gate_status_t status = gate_load(text, &bytes, path);
    if (status == GATE_OK)
        status = gate_read(course, line, text, bytes);
    free(text);
    return status;
}

const char *gate_message(gate_status_t status)
{
    switch (status) {
    case GATE_OK: return "ok";
    case GATE_ERR_ARG: return "invalid gate argument";
    case GATE_ERR_IO: return "cannot read the gate file";
    case GATE_ERR_SIZE: return "line or file is too long";
    case GATE_ERR_RECORD: return "unknown record, expected gate";
    case GATE_ERR_VALUE: return "expected a finite center and a normalizable facing";
    case GATE_ERR_CAPACITY: return "too many gates";
    case GATE_ERR_COUNT: return "gates are missing";
    }
    return "unknown gate error";
}

void gate_restart(gate_run_t *run)
{
    if (run)
        *run = (gate_run_t){0};
}

bool gate_is_finished(const gate_course_t *course, const gate_run_t *run)
{
    return course && run && course->count && run->next >= course->count;
}

gate_status_t gate_advance(const gate_course_t *course, gate_run_t *run, gate_move_t move)
{
    if (!gate_is_course(course) || !course->count || course->count > course->capacity || !run ||
        run->next > course->count || !gate_is_finite(move.from) || !gate_is_finite(move.to) ||
        !isfinite(move.dt_s) || move.dt_s < 0)
        return GATE_ERR_ARG;
    if (gate_is_finished(course, run))
        return GATE_OK;
    float passed = 0;
    while (run->next < course->count) {
        float share = 0;
        if (!gate_cross(&share, &course->gates[run->next], course->radius_m, move) ||
            share <= passed)
            break;
        passed = share;
        run->gate_s = run->elapsed_s + (double)share * (double)move.dt_s;
        run->next++;
    }
    run->elapsed_s = gate_is_finished(course, run) ? run->gate_s
                                                   : run->elapsed_s + (double)move.dt_s;
    return GATE_OK;
}

static bool gate_is_finite(vec3_t v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool gate_is_course(const gate_course_t *course)
{
    return course && course->gates && course->capacity &&
           course->expected <= course->capacity && isfinite(course->radius_m) &&
           course->radius_m > 0;
}

static gate_status_t gate_next_line(gate_reader_t *reader, char out[GATE_LINE_BYTES + 1])
{
    assert(reader && reader->offset < reader->bytes);
    const char *start = reader->text + reader->offset;
    size_t left = reader->bytes - reader->offset;
    const char *end = memchr(start, '\n', left);
    size_t length = end ? (size_t)(end - start) : left;
    reader->line++;
    reader->offset += length + (end != NULL);
    if (length && start[length - 1] == '\r')
        length--;
    if (length > GATE_LINE_BYTES)
        return GATE_ERR_SIZE;
    if (length && memchr(start, '\0', length))
        return GATE_ERR_VALUE;
    if (length)
        memcpy(out, start, length);
    out[length] = '\0';
    return GATE_OK;
}

static char *gate_word(char **cursor)
{
    static const char space[] = " \t";
    assert(cursor && *cursor);
    char *word = *cursor + strspn(*cursor, space);
    if (!*word)
        return NULL;
    char *end = word + strcspn(word, space);
    *cursor = *end ? end + 1 : end;
    *end = '\0';
    return word;
}

static gate_status_t gate_parse(gate_t *out, bool *out_found, char *line)
{
    assert(out && out_found && line);
    *out_found = false;
    line[strcspn(line, "#")] = '\0';
    char *word = gate_word(&line);
    if (!word)
        return GATE_OK;
    if (strcmp(word, "gate") != 0)
        return GATE_ERR_RECORD;
    float values[GATE_NUMBERS] = {0};
    for (size_t i = 0; i < GATE_NUMBERS; i++) {
        char *end = NULL;
        word = gate_word(&line);
        if (!word)
            return GATE_ERR_VALUE;
        values[i] = strtof(word, &end);
        if (end == word || *end || !isfinite(values[i]))
            return GATE_ERR_VALUE;
    }
    vec3_t facing = vec_make(values[3], values[4], values[5]);
    vec3_t unit = vec_normalize(facing);
    if (gate_word(&line) || !(fabsf(vec_length(unit) - 1) <= GATE_UNIT_EPS))
        return GATE_ERR_VALUE;
    out->center = vec_make(values[0], values[1], values[2]);
    out->facing = unit;
    *out_found = true;
    return GATE_OK;
}

static gate_status_t gate_scan(const gate_course_t *course, gate_reader_t *reader,
                               size_t *out_count, gate_t *out)
{
    assert(course && reader && out_count);
    size_t limit = course->expected ? course->expected : course->capacity;
    size_t count = 0;
    while (reader->offset < reader->bytes) {
        char line[GATE_LINE_BYTES + 1];
        gate_status_t status = gate_next_line(reader, line);
        if (status != GATE_OK)
            return status;
        gate_t gate = {0};
        bool found = false;
        status = gate_parse(&gate, &found, line);
        if (status != GATE_OK)
            return status;
        if (!found)
            continue;
        if (count == limit)
            return GATE_ERR_CAPACITY;
        if (out)
            out[count] = gate;
        count++;
    }
    if (!count || (course->expected && count != course->expected)) {
        reader->line++;
        return GATE_ERR_COUNT;
    }
    *out_count = count;
    return GATE_OK;
}

static gate_status_t gate_load(char *buffer, size_t *out_bytes, const char *path)
{
    assert(buffer && out_bytes && path);
    FILE *file = fopen(path, "rb");
    if (!file)
        return GATE_ERR_IO;
    size_t bytes = fread(buffer, 1, (size_t)GATE_TEXT_BYTES + 1, file);
    bool failed = ferror(file) != 0;
    if (fclose(file) != 0 || failed)
        return GATE_ERR_IO;
    if (bytes > GATE_TEXT_BYTES)
        return GATE_ERR_SIZE;
    *out_bytes = bytes;
    return GATE_OK;
}

static bool gate_cross(float *out_share, const gate_t *gate, float radius_m, gate_move_t move)
{
    assert(out_share && gate);
    float before = vec_dot(vec_sub(move.from, gate->center), gate->facing);
    float after = vec_dot(vec_sub(move.to, gate->center), gate->facing);
    if (!(before < 0 && after >= 0))
        return false;
    float share = before / (before - after);
    vec3_t hit = vec_add(move.from, vec_scale(vec_sub(move.to, move.from), share));
    *out_share = share;
    return vec_length(vec_sub(hit, gate->center)) <= radius_m;
}
