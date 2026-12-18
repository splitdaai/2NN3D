/* Versioned settings in caller storage. Validate the whole file before applying it. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "nn3d/settings.h"
#include "utf8.h"

enum {
    SETTINGS_FIRST_PRINTABLE = 32,
    SETTINGS_DELETE_BYTE = 127,
    SETTINGS_SEPARATORS = 2,
    SETTINGS_CRLF_BYTES = 2
};

#define SETTINGS_VERSION_KEY "version"
#define SETTINGS_HEADER SETTINGS_VERSION_KEY "=1"
#define SETTINGS_KEYS "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"

/* Both passes start from the same borrowed text. Each advances its own copy. */
typedef struct {
    const char *text;
    size_t size;
} settings_input_t;

/* Accept a non-empty unreserved key with portable spelling. */
static bool settings_is_key(const char *key);
/* Find a known key in a validated table, or NULL for a key the game ignores. */
static const settings_field_t *settings_find(settings_schema_t schema, const char *key);
/* Reject missing field data and duplicate destinations. */
static bool settings_is_schema_valid(settings_schema_t schema);
/* True for a required borrowed UTF-8 value free of ASCII controls. Exclude its terminator. */
static bool settings_is_printable(const char *value, size_t size);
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

static bool settings_is_printable(const char *value, size_t size)
{
    assert(value != NULL);
    assert(size <= SETTINGS_LINE_MAX);
    const uint8_t *bytes = (const uint8_t *)value;
    for (size_t i = 0; i < size; ++i) {
        if (bytes[i] < SETTINGS_FIRST_PRINTABLE || bytes[i] == SETTINGS_DELETE_BYTE)
            return false;
    }
    return utf8_is_valid(bytes, size);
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
    size_t length = strlen(value);
    if (!settings_is_key(line) || !settings_is_printable(value, length))
        return SETTINGS_ERR_LINE;
    const settings_field_t *field = settings_find(schema, line);
    if (!field)
        return SETTINGS_OK;

    const settings_rule_t *rule = field->rule;
    size_t bytes = length + 1;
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
    if (!settings_is_printable(field->value, value) ||
        (rule->is_valid && !rule->is_valid(field->value)))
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
