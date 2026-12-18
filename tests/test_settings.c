/* Exercises versioning, caller limits and all-or-defaults parsing without I/O. */
#include <string.h>

#include "nn3d/settings.h"
#include "test.h"

enum {
    TEST_SETTINGS_TEXT_BYTES = 128,
    TEST_SETTINGS_ACTION_BYTES = 16,
    TEST_SETTINGS_TOGGLE_BYTES = sizeof("off")
};

/* Validate a game-defined toggle without accepting numeric prefixes. */
static bool test_is_toggle(const char *value);
/* Check an exact fit, a short buffer and the defaults for missing fields. */
static void test_settings_round_trip(settings_schema_t schema);
/* Reject malformed inputs while retaining every original field. */
static void test_settings_failures(settings_schema_t schema);
/* Reject malformed fields before changing the output. */
static void test_settings_fields(settings_schema_t schema);
/* Exercise empty and invalid schemas. */
static void test_settings_schemas(void);
/* Exercise both sides of the encoded-line limit, including a CRLF ending. */
static void test_settings_limits(void);
/* Exercise legal scalar boundaries and broken encodings on both read and write. */
static void test_settings_utf8(void);
/* Exercise the same invalid byte sequence on both read and write. */
static void test_settings_bad_scalar(settings_schema_t schema, const char *valid,
                                      const char *invalid);

void test_settings_run(void)
{
    static const settings_rule_t rules[] = {
        {.key = "comfort", .is_valid = test_is_toggle},
        {.key = "bind.jump"}
    };
    char comfort[TEST_SETTINGS_TOGGLE_BYTES] = "on";
    char action[TEST_SETTINGS_ACTION_BYTES] = "Pad A=B";
    settings_field_t fields[] = {
        {.rule = &rules[0], .value = comfort, .capacity = sizeof(comfort)},
        {.rule = &rules[1], .value = action, .capacity = sizeof(action)}
    };
    settings_schema_t schema = {.fields = fields, .count = sizeof(fields) / sizeof(fields[0])};
    test_settings_round_trip(schema);
    test_settings_failures(schema);
    test_settings_fields(schema);

    size_t line = 1;
    fields[1].rule = fields[0].rule;
    test_check(settings_parse(schema, &line, NULL, 0) == SETTINGS_ERR_ARG && !line,
               "ambiguous schema rejected");
    fields[1].rule = NULL;
    test_check(settings_parse(schema, &line, NULL, 0) == SETTINGS_ERR_ARG && !line,
               "missing field rule rejected");
    test_settings_schemas();
    test_settings_limits();
    test_settings_utf8();
}

static bool test_is_toggle(const char *value)
{
    return strcmp(value, "on") == 0 || strcmp(value, "off") == 0;
}

static void test_settings_round_trip(settings_schema_t schema)
{
    char *comfort = schema.fields[0].value;
    char *action = schema.fields[1].value;
    char text[TEST_SETTINGS_TEXT_BYTES] = {0};
    const char encoded[] = "version=1\ncomfort=on\nbind.jump=Pad A=B\n";
    size_t bytes = 0;
    size_t line = 0;
    if (!test_check(settings_format(schema, text, &bytes, sizeof(encoded)) == SETTINGS_OK &&
                    bytes == sizeof(encoded) - 1 && !memcmp(text, encoded, sizeof(encoded)),
                    "format exactly fills output with a terminator"))
        return;
    memcpy(comfort, "off", sizeof("off"));
    action[0] = 0;
    test_check(settings_parse(schema, &line, text, bytes) == SETTINGS_OK && !line &&
               !strcmp(comfort, "on") && !strcmp(action, "Pad A=B"), "settings round trip");

    text[0] = '!';
    test_check(settings_format(schema, text, &bytes, bytes) == SETTINGS_ERR_LIMIT &&
               text[0] == '!', "short output remains untouched");
    const char mixed[] = "version=1\r\nunknown=ignored\r\ncomfort=on\r\ncomfort=off";
    test_check(settings_parse(schema, &line, mixed, sizeof(mixed) - 1) == SETTINGS_OK &&
               !strcmp(comfort, "off") && !strcmp(action, "Pad A=B"),
               "unknown ignored, last duplicate wins, no trailing newline needed");
    test_check(settings_parse(schema, &line, NULL, 0) == SETTINGS_OK && !line &&
               !strcmp(comfort, "off") && !strcmp(action, "Pad A=B"), "empty keeps defaults");
}

static void test_settings_failures(settings_schema_t schema)
{
    char *comfort = schema.fields[0].value;
    char *action = schema.fields[1].value;
    memcpy(comfort, "off", sizeof("off"));
    memcpy(action, "Pad A=B", sizeof("Pad A=B"));
    size_t line = 0;
    static const struct {
        const char *text;
        settings_status_t status;
        size_t line;
    } failures[] = {
        {"version=2\ncomfort=on", SETTINGS_ERR_VERSION, 1},
        {"version=one\n", SETTINGS_ERR_LINE, 1},
        {"comfort=on", SETTINGS_ERR_LINE, 1},
        {"version=1\ncomfort=on\ninvalid", SETTINGS_ERR_LINE, 3},
        {"version=1\n=empty-key", SETTINGS_ERR_LINE, 2},
        {"version=1\nbind.jump=A\ncomfort=bad", SETTINGS_ERR_VALUE, 3},
        {"version=1\ncomfort=long", SETTINGS_ERR_LIMIT, 2},
        {"version=1\nversion=2", SETTINGS_ERR_LINE, 2},
        {"version=1\ncomfort=on\r", SETTINGS_ERR_LINE, 2}
    };
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        const char *input = failures[i].text;
        settings_status_t status = settings_parse(schema, &line, input, strlen(input));
        test_check(status == failures[i].status && line == failures[i].line &&
                   !strcmp(comfort, "off") && !strcmp(action, "Pad A=B"),
                   "bad field reports its line and rolls back earlier fields");
    }
    const char nul[] = "version=1\ncomfort=on\0trailing";
    test_check(settings_parse(schema, &line, nul, sizeof(nul) - 1) == SETTINGS_ERR_LINE &&
               line == 2 && !strcmp(comfort, "off"), "embedded NUL rejected");
}

static void test_settings_fields(settings_schema_t schema)
{
    char text[TEST_SETTINGS_TEXT_BYTES] = {0};
    char *action = schema.fields[1].value;
    size_t bytes = 0;
    action[0] = '\n';
    test_check(settings_format(schema, text, &bytes, sizeof(text)) == SETTINGS_ERR_VALUE,
               "a value cannot inject another line");
    memset(action, 'x', schema.fields[1].capacity);
    test_check(settings_format(schema, text, &bytes, sizeof(text)) == SETTINGS_ERR_LIMIT,
               "unterminated caller value has bounded scan");
}

static void test_settings_schemas(void)
{
    const char mixed[] = "version=1\nunknown=ignored";
    char text[TEST_SETTINGS_TEXT_BYTES] = {0};
    size_t bytes = 0;
    size_t line = 0;
    settings_schema_t missing = {.count = 1};
    text[0] = '!';
    test_check(settings_parse(missing, &line, mixed, sizeof(mixed) - 1) == SETTINGS_ERR_ARG &&
               line == 0, "a nonempty schema requires a field table");
    test_check(settings_format(missing, text, &bytes, sizeof(text)) == SETTINGS_ERR_ARG &&
               text[0] == '!', "a missing field table leaves the output untouched");
    settings_schema_t empty = {0};
    test_check(settings_parse(empty, &line, mixed, sizeof(mixed) - 1) == SETTINGS_OK &&
               settings_format(empty, text, &bytes, sizeof(text)) == SETTINGS_OK &&
               !strcmp(text, "version=1\n"), "an empty schema writes just the header");
}

static void test_settings_utf8(void)
{
    static const char valid[] = "\xc2\x80\xdf\xbf\xe0\xa0\x80\xed\x9f\xbf"
                                "\xee\x80\x80\xf0\x90\x80\x80\xf4\x8f\xbf\xbf";
    char value[sizeof(valid)] = {0};
    char text[TEST_SETTINGS_TEXT_BYTES] = {0};
    static const settings_rule_t rules[] = {{.key = "key"}};
    settings_field_t field = {.rule = rules, .value = value, .capacity = sizeof(value)};
    settings_schema_t schema = {.fields = &field, .count = 1};
    size_t bytes = 0;
    size_t line = 0;
    memcpy(value, valid, sizeof(valid));
    if (!test_check(settings_format(schema, text, &bytes, sizeof(text)) == SETTINGS_OK,
                    "encode legal UTF-8 boundaries"))
        return;
    value[0] = 0;
    test_check(settings_parse(schema, &line, text, bytes) == SETTINGS_OK &&
               !memcmp(value, valid, sizeof(valid)), "preserve UTF-8 bytes");

    static const char *const invalid[] = {
        "\x1f", "\x7f", "\xe1\x80\x7f", "\xf1\x80\xc0\x80", "\xf4\x8f\x80\xc0",
        "\x80", "\xc0\xaf", "\xc2", "\xe0\x9f\xbf", "\xed\xa0\x80", "\xee\x80",
        "\xf0\x8f\xbf\xbf", "\xf0\x90\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80"
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        test_settings_bad_scalar(schema, valid, invalid[i]);
}

static void test_settings_bad_scalar(settings_schema_t schema, const char *valid,
                                      const char *invalid)
{
    static const char prefix[] = "version=1\nkey=";
    char text[TEST_SETTINGS_TEXT_BYTES] = "!";
    char *value = schema.fields[0].value;
    size_t bytes = 0;
    size_t line = 0;
    size_t length = strlen(invalid);
    memcpy(value, invalid, length + 1);
    test_check(settings_format(schema, text, &bytes, sizeof(text)) == SETTINGS_ERR_VALUE &&
               text[0] == '!', "invalid settings text leaves output unchanged");
    memcpy(text, prefix, sizeof(prefix) - 1);
    memcpy(text + sizeof(prefix) - 1, invalid, length);
    memcpy(value, valid, strlen(valid) + 1);
    bytes = sizeof(prefix) - 1 + length;
    test_check(settings_parse(schema, &line, text, bytes) == SETTINGS_ERR_LINE &&
               line == 2 && !strcmp(value, valid),
               "invalid settings text reports the damaged line and preserves defaults");
}

static void test_settings_limits(void)
{
    static const char prefix[] = "version=1\nk=";
    char input[sizeof(prefix) + SETTINGS_LINE_MAX] = {0};
    memcpy(input, prefix, sizeof(prefix) - 1);
    size_t size = sizeof(prefix) - 1;
    memset(input + size, 'x', SETTINGS_LINE_MAX - 2);
    size += SETTINGS_LINE_MAX - 2;
    input[size++] = '\r';
    input[size++] = '\n';
    char value[SETTINGS_LINE_MAX] = {0};
    static const settings_rule_t rules[] = {{.key = "k"}};
    settings_field_t field = {.rule = rules, .value = value, .capacity = sizeof(value)};
    settings_schema_t schema = {.fields = &field, .count = 1};
    size_t line = 0;
    test_check(settings_parse(schema, &line, input, size) == SETTINGS_OK &&
               strlen(value) == SETTINGS_LINE_MAX - 2, "longest legal CRLF line");
    input[size - 2] = 'y';
    value[0] = 0;
    test_check(settings_parse(schema, &line, input, size) == SETTINGS_ERR_LIMIT &&
               line == 2 && !value[0], "overlong line leaves destination untouched");
}
