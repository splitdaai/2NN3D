/* Versioned settings in caller storage. Validate the whole file before applying it. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "nn3d/settings.h"

enum {
    SETTINGS_FIRST_PRINTABLE = 32,
    SETTINGS_DELETE_BYTE = 127,
    SETTINGS_SEPARATORS = 2,
    SETTINGS_CRLF_BYTES = 2,
    SETTINGS_UTF8_PREFIX_BYTES = 2,
    SETTINGS_CONTINUATION_MIN = 0x80,
    SETTINGS_CONTINUATION_MAX = 0xbf
};

#define SETTINGS_VERSION_KEY "version"
#define SETTINGS_HEADER SETTINGS_VERSION_KEY "=1"
#define SETTINGS_KEYS "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"

/* Both passes start from the same borrowed text. Each advances its own copy. */
typedef struct {
    const char *text;
    size_t size;
} settings_input_t;

/* Restricted second bytes rule out overlong forms, surrogates and values above U+10FFFF.
 * The remaining bytes must all be ordinary continuations. */
typedef struct {
    uint8_t first_min;
    uint8_t first_max;
    uint8_t second_min;
    uint8_t second_max;
    size_t remaining;
} settings_range_t;

/* Accept a non-empty unreserved key with portable spelling. */
static bool settings_is_key(const char *key);
/* Find a known key in a validated table, or NULL for a key the game ignores. */
static const settings_field_t *settings_find(settings_schema_t schema, const char *key);
/* Reject missing field data and duplicate destinations. */
static bool settings_is_schema_valid(settings_schema_t schema);
/* Count bytes in a non-ASCII scalar in terminated text, or zero for a malformed sequence. */
static size_t settings_scalar_bytes(const uint8_t *text);
/* Require well-formed UTF-8 without ASCII controls before passing text to a game. */
static bool settings_is_printable(const char *value);
/* Distinguish an unsupported version number from a malformed header. */
static settings_status_t settings_header(const char *line);
/* Validate a key and value or commit them after a successful validation pass. */
static settings_status_t settings_entry(settings_schema_t schema, char *line, bool commit);
/* Consume one line including its optional ending. Terminate it in SETTINGS_LINE_MAX + 1 bytes. */
static settings_status_t settings_next_line(settings_input_t *input, char *out);
/* Report the first failing line, or zero on success. */
static settings_status_t settings_scan(settings_schema_t schema, size_t *line,
                                       settings_input_t input, bool commit);
/* Check that one value can be saved and return its line length including LF. */
static settings_status_t settings_measure(size_t *bytes, const settings_field_t *field);
/* Append a previously measured field, returning the number of bytes written. */
static size_t settings_write_field(char *out, const settings_field_t *field);

settings_status_t settings_parse(settings_schema_t schema, size_t *line, const char *text,
                                 size_t size)
{
    if (!line)
        return SETTINGS_ERR_ARG;
    *line = 0;
    if ((!text && size) || !settings_is_schema_valid(schema))
        return SETTINGS_ERR_ARG;
    settings_input_t input = {.text = text, .size = size};
    settings_status_t result = settings_scan(schema, line, input, false);
    if (result != SETTINGS_OK)
        return result;
    return settings_scan(schema, line, input, true);
}

settings_status_t settings_format(settings_schema_t schema, char *out, size_t *written,
                                  size_t capacity)
{
    if (!out || !written || !settings_is_schema_valid(schema))
        return SETTINGS_ERR_ARG;
    /* The header's terminating zero takes the place of the first newline here. */
    size_t used = sizeof(SETTINGS_HEADER);
    if (used >= capacity)
        return SETTINGS_ERR_LIMIT;
    for (size_t i = 0; i < schema.count; ++i) {
        size_t bytes = 0;
        settings_status_t status = settings_measure(&bytes, &schema.fields[i]);
        if (status != SETTINGS_OK)
            return status;
        if (bytes >= capacity - used)
            return SETTINGS_ERR_LIMIT;
        used += bytes;
    }

    memcpy(out, SETTINGS_HEADER "\n", sizeof(SETTINGS_HEADER));
    size_t offset = sizeof(SETTINGS_HEADER);
    for (size_t i = 0; i < schema.count; ++i)
        offset += settings_write_field(out + offset, &schema.fields[i]);
    assert(offset == used && offset < capacity);
    out[offset] = 0;
    *written = offset;
    return SETTINGS_OK;
}

static bool settings_is_key(const char *key)
{
    assert(key);
    return *key && strcmp(key, SETTINGS_VERSION_KEY) != 0 && key[strspn(key, SETTINGS_KEYS)] == 0;
}

static const settings_field_t *settings_find(settings_schema_t schema, const char *key)
{
    assert(key && (schema.fields || !schema.count));
    for (size_t i = 0; i < schema.count; ++i) {
        const settings_rule_t *rule = schema.fields[i].rule;
        if (strcmp(rule->key, key) == 0)
            return &schema.fields[i];
    }
    return NULL;
}

static bool settings_is_schema_valid(settings_schema_t schema)
{
    if (!schema.fields && schema.count)
        return false;
    for (size_t i = 0; i < schema.count; ++i) {
        const settings_field_t *field = &schema.fields[i];
        const settings_rule_t *rule = field->rule;
        if (!rule || !rule->key || !field->value || !field->capacity)
            return false;
        if (!settings_is_key(rule->key) || strlen(rule->key) >= SETTINGS_LINE_MAX)
            return false;
        settings_schema_t prior = {.fields = schema.fields, .count = i};
        if (settings_find(prior, rule->key))
            return false;
    }
    return true;
}

static size_t settings_scalar_bytes(const uint8_t *text)
{
    static const settings_range_t ranges[] = {
        {0xc2, 0xdf, 0x80, 0xbf, 0},
        {0xe0, 0xe0, 0xa0, 0xbf, 1},
        {0xe1, 0xec, 0x80, 0xbf, 1},
        {0xed, 0xed, 0x80, 0x9f, 1},
        {0xee, 0xef, 0x80, 0xbf, 1},
        {0xf0, 0xf0, 0x90, 0xbf, 2},
        {0xf1, 0xf3, 0x80, 0xbf, 2},
        {0xf4, 0xf4, 0x80, 0x8f, 2}
    };
    assert(text && *text >= SETTINGS_CONTINUATION_MIN);
    const size_t count = sizeof(ranges) / sizeof(ranges[0]);
    size_t i = 0;
    while (i < count && text[0] > ranges[i].first_max)
        ++i;
    if (i == count || text[0] < ranges[i].first_min)
        return 0;
    const settings_range_t *range = &ranges[i];
    if (text[1] < range->second_min || text[1] > range->second_max)
        return 0;
    /* A premature terminator fails the current byte check before we look any further. */
    size_t bytes = SETTINGS_UTF8_PREFIX_BYTES;
    for (size_t n = 0; n < range->remaining; ++n) {
        if (text[bytes] < SETTINGS_CONTINUATION_MIN || text[bytes] > SETTINGS_CONTINUATION_MAX)
            return 0;
        ++bytes;
    }
    return bytes;
}

static bool settings_is_printable(const char *value)
{
    assert(value);
    const uint8_t *p = (const uint8_t *)value;
    while (*p) {
        if (*p < SETTINGS_FIRST_PRINTABLE || *p == SETTINGS_DELETE_BYTE)
            return false;
        size_t bytes = *p < SETTINGS_CONTINUATION_MIN ? 1 : settings_scalar_bytes(p);
        if (!bytes)
            return false;
        p += bytes;
    }
    return true;
}

static settings_status_t settings_header(const char *line)
{
    assert(line);
    if (strcmp(line, SETTINGS_HEADER) == 0)
        return SETTINGS_OK;
    static const char prefix[] = SETTINGS_VERSION_KEY "=";
    if (strncmp(line, prefix, sizeof(prefix) - 1) != 0)
        return SETTINGS_ERR_LINE;
    const char *version = line + sizeof(prefix) - 1;
    if (!*version || version[strspn(version, "0123456789")])
        return SETTINGS_ERR_LINE;
    return SETTINGS_ERR_VERSION;
}

static settings_status_t settings_entry(settings_schema_t schema, char *line, bool commit)
{
    assert(line);
    char *separator = strchr(line, '=');
    if (!separator)
        return SETTINGS_ERR_LINE;
    *separator = 0;
    const char *value = separator + 1;
    if (!settings_is_key(line) || !settings_is_printable(value))
        return SETTINGS_ERR_LINE;
    const settings_field_t *field = settings_find(schema, line);
    if (!field)
        return SETTINGS_OK;

    const settings_rule_t *rule = field->rule;
    size_t bytes = strlen(value) + 1;
    if (bytes > field->capacity)
        return SETTINGS_ERR_LIMIT;
    if (commit)
        memcpy(field->value, value, bytes);
    else if (rule->is_valid && !rule->is_valid(value))
        return SETTINGS_ERR_VALUE;
    return SETTINGS_OK;
}

static settings_status_t settings_next_line(settings_input_t *input, char *out)
{
    assert(input && input->size && input->text && out);
    const size_t limit = SETTINGS_LINE_MAX + SETTINGS_CRLF_BYTES;
    size_t scan = input->size < limit ? input->size : limit;
    const char *lf = memchr(input->text, '\n', scan);
    size_t bytes = lf ? (size_t)(lf - input->text) : scan;
    size_t consumed = bytes + (lf ? 1u : 0u);
    if (lf && bytes && input->text[bytes - 1] == '\r')
        --bytes;
    if (bytes > SETTINGS_LINE_MAX)
        return SETTINGS_ERR_LIMIT;
    if (memchr(input->text, 0, bytes))
        return SETTINGS_ERR_LINE;
    assert(consumed <= input->size);
    memcpy(out, input->text, bytes);
    out[bytes] = 0;
    input->text += consumed;
    input->size -= consumed;
    return SETTINGS_OK;
}

static settings_status_t settings_scan(settings_schema_t schema, size_t *line,
                                       settings_input_t input, bool commit)
{
    assert(line && *line == 0);
    char scratch[SETTINGS_LINE_MAX + 1] = {0};
    while (input.size) {
        ++*line;
        settings_status_t status = settings_next_line(&input, scratch);
        if (status != SETTINGS_OK)
            return status;
        status = *line == 1 ? settings_header(scratch) : settings_entry(schema, scratch, commit);
        if (status != SETTINGS_OK)
            return status;
    }
    *line = 0;
    return SETTINGS_OK;
}

static settings_status_t settings_measure(size_t *bytes, const settings_field_t *field)
{
    assert(bytes && field && field->rule);
    const settings_rule_t *rule = field->rule;
    if (!memchr(field->value, 0, field->capacity))
        return SETTINGS_ERR_LIMIT;
    size_t key = strlen(rule->key);
    size_t value = strlen(field->value);
    if (value > SETTINGS_LINE_MAX - key - 1)
        return SETTINGS_ERR_LIMIT;
    if (!settings_is_printable(field->value) || (rule->is_valid && !rule->is_valid(field->value)))
        return SETTINGS_ERR_VALUE;
    *bytes = key + value + SETTINGS_SEPARATORS;
    return SETTINGS_OK;
}

static size_t settings_write_field(char *out, const settings_field_t *field)
{
    assert(out && field && field->rule);
    const settings_rule_t *rule = field->rule;
    size_t key = strlen(rule->key);
    size_t value = strlen(field->value);
    assert(key + value + 1 <= SETTINGS_LINE_MAX);
    memcpy(out, rule->key, key);
    out[key] = '=';
    memcpy(out + key + 1, field->value, value);
    out[key + 1 + value] = '\n';
    return key + value + SETTINGS_SEPARATORS;
}
