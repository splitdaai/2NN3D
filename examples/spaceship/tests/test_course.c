/* Exercise the route loader used by the interactive flight and rendering tests. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "route.h"

enum { TEST_LINE_BYTES = 192, TEST_MAX_LINES = 4096 };

#define FIRST_GATE "gate 0 60 -10\n"
#define OTHER_GATES "gate 1 60 -20\ngate 2 60 -30\ngate 3 60 -40\n" \
                    "gate -4 60 -50\ngate 5 60 -60\n"

typedef struct {
    const char *text;
    spaceship_route_status_t status;
    size_t line;
} route_case_t;

static const route_case_t TEST_CASES[] = {
    {"", ROUTE_ERR_INCOMPLETE, 1},
    {"# course\r\n\nunknown 0 60 -10", ROUTE_ERR_RECORD, 3},
    {"  # comment without newline", ROUTE_ERR_INCOMPLETE, 2},
    {FIRST_GATE "gate 1 60 -20", ROUTE_ERR_INCOMPLETE, 3},
    {OTHER_GATES, ROUTE_ERR_INCOMPLETE, 6},
    {"gate 0 60", ROUTE_ERR_FIELDS, 1},
    {"gate 0 60 -1 extra", ROUTE_ERR_FIELDS, 1},
    {"gate 0 60 -1m", ROUTE_ERR_FIELDS, 1},
    {"gate 1-3 60 -10", ROUTE_ERR_FIELDS, 1},
    {"gate nan 60 -10", ROUTE_ERR_FIELDS, 1},
    {"gate 0 infinity -10", ROUTE_ERR_FIELDS, 1},
    {"gate 0 60 -1e999", ROUTE_ERR_FIELDS, 1},
    {"gate 1e-999 60 -1", ROUTE_ERR_FIELDS, 1},
    {"gate 1801 60 -1", ROUTE_ERR_FIELDS, 1},
    {"gate -1801 60 -1", ROUTE_ERR_FIELDS, 1},
    {"gate 0 7 -1", ROUTE_ERR_FIELDS, 1},
    {"gate 0 1251 -1", ROUTE_ERR_FIELDS, 1},
    {"gate 0 60 -1801", ROUTE_ERR_FIELDS, 1},
    {"gate 0 60 0", ROUTE_ERR_FIELDS, 1},
    {FIRST_GATE "gate 1 60 -10", ROUTE_ERR_FIELDS, 2},
    {FIRST_GATE "gate 1 60 -9", ROUTE_ERR_FIELDS, 2},
    {FIRST_GATE OTHER_GATES "gate 6 60 -70", ROUTE_ERR_LIMIT, 7},
    {FIRST_GATE OTHER_GATES "wrong", ROUTE_ERR_RECORD, 7}
};

/* Load the flight asset and verify the launch approach and final checkpoint. */
static bool test_shipped(const char *path);

/* Check the diagnostic and ensure a failed read preserves every prior gate. */
static bool test_load(const char *path, spaceship_route_status_t want, size_t line);

/* Write exactly size bytes, including binary and unterminated records. */
static bool test_write(const char *path, const char *data, size_t size);

/* Check field mapping, the inclusive flight bounds and a final record without a newline. */
static bool test_mapping(const char *path);

/* Exercise both sides of the byte and physical line limits and reject embedded zeroes. */
static bool test_limits(const char *path);

int main(int argc, char **argv)
{
    enum { TEST_ARGS = 3, TEST_SCRATCH = 1, TEST_SHIPPED = 2 };
    if (argc != TEST_ARGS || !test_shipped(argv[TEST_SHIPPED]))
        return EXIT_FAILURE;
    const char *path = argv[TEST_SCRATCH];
    for (size_t i = 0; i < sizeof(TEST_CASES) / sizeof(TEST_CASES[0]); ++i) {
        const route_case_t *item = &TEST_CASES[i];
        if (!test_write(path, item->text, strlen(item->text)) ||
            !test_load(path, item->status, item->line)) {
            fprintf(stderr, "Flight route case %zu failed. Input: %s\n", i, item->text);
            return EXIT_FAILURE;
        }
    }
    bool passed = test_mapping(path) && test_limits(path);
    if (remove(path) != 0 || !test_load(path, ROUTE_ERR_IO, 0))
        return EXIT_FAILURE;
    return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool test_shipped(const char *path)
{
    spaceship_route_t route = {0};
    size_t line = 0;
    spaceship_route_status_t status = spaceship_route_load(&route, &line, path);
    if (status != ROUTE_OK) {
        fprintf(stderr, "%s at %s line %zu\n", spaceship_route_message(status), path, line);
        return false;
    }
    vec3_t first = route.gates[0];
    vec3_t finish = route.gates[SPACESHIP_GATE_COUNT - 1];
    if (first.x == 0 && first.y == 60 && first.z == -62 && finish.z == -648)
        return true;
    fputs("The shipped route changed its launch or finish plane.\n", stderr);
    return false;
}

static bool test_load(const char *path, spaceship_route_status_t want, size_t line)
{
    spaceship_route_t route;
    memset(&route, 0x5a, sizeof(route));
    unsigned char before[sizeof(route)];
    memcpy(before, &route, sizeof(route));
    size_t actual_line = 1;
    spaceship_route_status_t status = spaceship_route_load(&route, &actual_line, path);
    bool preserved = status == ROUTE_OK || memcmp(before, &route, sizeof(route)) == 0;
    if (status == want && actual_line == line && preserved)
        return true;
    fprintf(stderr, "Expected %s on line %zu, got %s on line %zu. Output preserved: %d\n",
            spaceship_route_message(want), line, spaceship_route_message(status), actual_line,
            (int)preserved);
    return false;
}

static bool test_write(const char *path, const char *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    size_t written = fwrite(data, 1, size, file);
    return fclose(file) == 0 && written == size;
}

static bool test_mapping(const char *path)
{
    static const char bounds[] =
        "\tgate -1800 8 -1  # start\r\ngate 1800 1250 -2\ngate 5.5 20.25 -3.75\n"
        "gate 10 40 -4\ngate -2 45 -5\ngate 0 50 -1800";
    if (!test_write(path, bounds, sizeof(bounds) - 1))
        return false;
    spaceship_route_t route = {0};
    size_t line = 1;
    spaceship_route_status_t status = spaceship_route_load(&route, &line, path);
    vec3_t middle = route.gates[2];
    if (status == ROUTE_OK && !line && route.gates[0].x == -1800 && route.gates[1].y == 1250 &&
        middle.x == 5.5f && middle.y == 20.25f && middle.z == -3.75f &&
        route.gates[SPACESHIP_GATE_COUNT - 1].z == -1800)
        return true;
    fprintf(stderr, "Boundary route failed with %s at line %zu.\n",
            spaceship_route_message(status), line);
    return false;
}

static bool test_limits(const char *path)
{
    static const char binary[] = FIRST_GATE "gate 2 60 -20\0hidden";
    if (!test_write(path, binary, sizeof(binary) - 1) || !test_load(path, ROUTE_ERR_FIELDS, 2))
        return false;

    static const char valid[] = FIRST_GATE OTHER_GATES;
    char text[TEST_MAX_LINES + sizeof(valid)];
    size_t blanks = TEST_MAX_LINES - SPACESHIP_GATE_COUNT;
    memset(text, '\n', blanks + 1);
    memcpy(text + blanks + 1, valid, sizeof(valid) - 1);
    size_t bytes = blanks + sizeof(valid);
    if (!test_write(path, text + 1, bytes - 1) || !test_load(path, ROUTE_OK, 0) ||
        !test_write(path, text, bytes) || !test_load(path, ROUTE_ERR_LIMIT, TEST_MAX_LINES + 1))
        return false;

    memset(text, ' ', TEST_LINE_BYTES);
    text[TEST_LINE_BYTES] = '\n';
    memcpy(text + TEST_LINE_BYTES + 1, valid, sizeof(valid) - 1);
    bytes = TEST_LINE_BYTES + sizeof(valid);
    return test_write(path, text + 1, bytes - 1) && test_load(path, ROUTE_OK, 0) &&
           test_write(path, text, bytes) && test_load(path, ROUTE_ERR_LIMIT, 1);
}
