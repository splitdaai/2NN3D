/* test_course.c: exercises the same file loader used by the game. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "demo_actions.h"
#include "course.h"

typedef struct {
    const char *text;
    course_status_t status;
    size_t line;
} course_case_t;

#define TEST_PLAYER "player 0 16 0 0 0 1\n"
#define TEST_PANEL "panel -1 2 3 4 5 0 0.1 1 0.8\n"
#define TEST_CRATE "crate 0 10 1 1 0 0 0 1\n"
#define TEST_PUSH "push-crate 0 10 1 1 0 0 0 1\n"
#define TEST_AXIS "axis forward keys w s\n"
#define TEST_EDGE "edge quit escape\n"

static const course_case_t TEST_CASES[] = {
    {"", COURSE_ERR_INCOMPLETE, 1},
    {TEST_PLAYER TEST_CRATE, COURSE_ERR_INCOMPLETE, 3},
    {TEST_PLAYER TEST_CRATE TEST_AXIS, COURSE_ERR_INCOMPLETE, 4},
    {TEST_PLAYER TEST_CRATE TEST_EDGE, COURSE_ERR_INCOMPLETE, 4},
    {"# header\n\nunknown 1\n", COURSE_ERR_RECORD, 3},
    {"  # comment without newline", COURSE_ERR_INCOMPLETE, 2},
    {TEST_PLAYER TEST_PLAYER, COURSE_ERR_FIELDS, 2},
    {TEST_PANEL TEST_PANEL, COURSE_ERR_FIELDS, 2},
    {"panel 0 0 1 1 1 1 1 1", COURSE_ERR_FIELDS, 1},
    {"panel 0 0 0 1 1 1 1 1 1", COURSE_ERR_FIELDS, 1},
    {"panel 0 0 1 -1 1 1 1 1 1", COURSE_ERR_FIELDS, 1},
    {"panel 0 0 1 1 0 1 1 1 1", COURSE_ERR_FIELDS, 1},
    {"panel 0 0 1 1 1 -1 1 1 1", COURSE_ERR_FIELDS, 1},
    {"panel 0 0 1 1 1 1 1 1 1.1", COURSE_ERR_FIELDS, 1},
    {"panel 0 0 1 1 1 1 nan 1 1", COURSE_ERR_FIELDS, 1},
    {"player nan 10 0 0 0 1", COURSE_ERR_FIELDS, 1},
    {"player 0 10 0 0 0 0", COURSE_ERR_FIELDS, 1},
    {"player 0 10 0 0 0 1 extra", COURSE_ERR_FIELDS, 1},
    {"rock 0 0 0 0 0 0 0 1", COURSE_ERR_FIELDS, 1},
    {"rock 0 0 1 0 0 0.1 0 1", COURSE_ERR_FIELDS, 1},
    {"rock 0 0 1 01 0 0 0 1", COURSE_ERR_FIELDS, 1},
    {"edge 9 41", COURSE_ERR_FIELDS, 1},
    {"axis forward keys w spaceship", COURSE_ERR_FIELDS, 1},
    {"axis parking-brake keys w s", COURSE_ERR_FIELDS, 1},
    {"axis parking-brake mouse-x", COURSE_ERR_FIELDS, 1},
    {"axis brake keys lshift s", COURSE_ERR_FIELDS, 1},
    {"axis brake pad-left-x", COURSE_ERR_FIELDS, 1},
    {"axis brake mouse-y", COURSE_ERR_FIELDS, 1},
    {TEST_PLAYER TEST_PUSH "axis brake pad-right-trigger\n" TEST_EDGE, COURSE_OK, 0},
    {"step 0 0 1", COURSE_ERR_FIELDS, 1},
    {"step 0 0 0 1", COURSE_ERR_FIELDS, 1},
    {"step 0 0 1 -1", COURSE_ERR_FIELDS, 1},
    {"step 0 0 1 inf", COURSE_ERR_FIELDS, 1},
    {TEST_PLAYER "step -3 16 2.4 0.2\n"
                 "axis parking-brake keys space none\nedge parking-brake space", COURSE_OK, 0},
    {"axis look-x mouse-x a", COURSE_ERR_FIELDS, 1},
    {"edge quit count", COURSE_ERR_FIELDS, 1},
    {"axis forward keys count w", COURSE_ERR_FIELDS, 1},
    {"edge quit none", COURSE_ERR_FIELDS, 1},
    {TEST_PUSH TEST_PUSH, COURSE_ERR_FIELDS, 2},
    {"push-crate 0 0 1 0 0 0 0 1", COURSE_ERR_FIELDS, 1},
    {TEST_EDGE "\t" TEST_AXIS TEST_CRATE "# a comment\n\nplayer 0 0 0 1 0 1", COURSE_OK, 0}
};

/* Replaces the scratch file and checks the loader's result and error location. */
static bool test_case(const char *path, course_case_t item);

/* Writes a repeated record and checks which physical line overflowed. */
static bool test_limit(const char *path, const char *record, size_t limit);

/* Checks malformed physical records, including embedded zero bytes. */
static bool test_raw_record(const char *path, const char *bytes, size_t size, course_status_t want);

/* Verifies named bindings, normalized rotation and order-independent push selection. */
static bool test_mapping(const char *path);

/* Loads the generated asset used by the game. */
static bool test_shipped(const char *path);

int main(int argc, char **argv)
{
    enum { TEST_ARGS = 3, TEST_SCRATCH = 1, TEST_SHIPPED = 2 };
    if (argc != TEST_ARGS)
        return EXIT_FAILURE;
    bool passed = test_shipped(argv[TEST_SHIPPED]);
    for (size_t i = 0; i < sizeof(TEST_CASES) / sizeof(TEST_CASES[0]); i++) {
        bool ok = test_case(argv[TEST_SCRATCH], TEST_CASES[i]);
        passed = passed && ok;
    }
    const char *path = argv[TEST_SCRATCH];
    enum { TEST_LONG_LINE = 192, TEST_MAX_LINES = 4096 };
    char long_line[TEST_LONG_LINE] = {0};
    memset(long_line, ' ', sizeof(long_line));
    bool overlong = test_raw_record(path, long_line, sizeof(long_line), COURSE_ERR_LIMIT);
    const char binary[] = "player\0 0";
    bool nul = test_raw_record(path, binary, sizeof(binary) - 1, COURSE_ERR_FIELDS);
    bool lines = test_limit(path, "\n", TEST_MAX_LINES);
    passed = passed && overlong && nul && lines;
    bool mapped = test_mapping(path);
    bool props = test_limit(path, TEST_CRATE, COURSE_MAX_PROPS);
    bool axes = test_limit(path, TEST_AXIS, COURSE_MAX_BINDINGS);
    bool edges = test_limit(path, TEST_EDGE, COURSE_MAX_BINDINGS);
    int removed = remove(path);
    course_t course = {0};
    size_t line = 1;
    course_status_t missing = course_load(&course, &line, path);
    return passed && mapped && props && axes && edges && removed == 0 &&
           missing == COURSE_ERR_IO && line == 0
        ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool test_case(const char *path, course_case_t item)
{
    assert(path != NULL);
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return false;
    int written = fputs(item.text, file);
    int closed = fclose(file);
    if (written == EOF || closed != 0)
        return false;
    course_t course = {0};
    size_t line = 0;
    course_status_t status = course_load(&course, &line, path);
    if (status == item.status && (status == COURSE_OK || line == item.line))
        return true;
    fprintf(stderr, "%s -> %s at line %zu\n", item.text, course_message(status), line);
    return false;
}

static bool test_limit(const char *path, const char *record, size_t limit)
{
    assert(path != NULL && record != NULL);
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return false;
    for (size_t i = 0; i <= limit; i++)
        fputs(record, file);
    int closed = fclose(file);
    course_t course = {0};
    size_t line = 0;
    course_status_t status = course_load(&course, &line, path);
    return closed == 0 && status == COURSE_ERR_LIMIT && line == limit + 1;
}

static bool test_shipped(const char *path)
{
    assert(path != NULL);
    course_t course = {0};
    size_t line = 0;
    course_status_t status = course_load(&course, &line, path);
    const course_panel_t panel = course.panel;
    bool valid_panel = course.has_panel &&
           panel.x_m == 0 && panel.z_m == 13.5f && panel.size_m.x == 4 &&
           panel.size_m.y == 0.012f && panel.size_m.z == 8 && panel.tint.x == 0.10f &&
           panel.tint.y == 0.22f && panel.tint.z == 0.26f && panel.mix == 0.84f;
    if (!valid_panel)
        return false;
    if (status != COURSE_OK || course.push_prop >= course.prop_count)
        return false;
    input_t input = {0};
    input_map_t map = {.edges = course.edges, .edge_count = course.edge_count};
    if (input_init(&input, map) != INPUT_OK)
        return false;
    input_feed_key(&input, INPUT_KEY_TAB, true);
    bool keyboard = input_is_pressed(&input, DEMO_ACTION_PAUSE);
    input_end_frame(&input);
    bool held = input_is_pressed(&input, DEMO_ACTION_PAUSE);
    input_feed_pad_button(&input, INPUT_PAD_START, true);
    bool controller = input_is_pressed(&input, DEMO_ACTION_PAUSE);
    return course.props[course.push_prop].dynamic && keyboard && !held && controller;
}

/* Parses a reordered fixture and checks the resulting game data. */
static bool test_mapping(const char *path)
{
    assert(path != NULL);
    course_case_t item = {TEST_PUSH TEST_AXIS "rock 1 1 1 0 0 1 0 1\n"
                          TEST_PLAYER "edge parking-brake space", COURSE_OK, 0};
    bool written = test_case(path, item);
    course_t course = {0};
    size_t line = 0;
    course_status_t status = course_load(&course, &line, path);
    if (!written || status != COURSE_OK || course.push_prop != 0)
        return false;
    const input_axis_bind_t axis = course.axes[0];
    quat_t rotation = course.props[1].rotation;
    return course.props[course.push_prop].dynamic && course.props[course.push_prop].z_m == 10 &&
           course.push_prop + 1 < course.prop_count && axis.action == DEMO_ACTION_FORWARD &&
           axis.positive == INPUT_KEY_W && axis.negative == INPUT_KEY_S &&
           course.edges[0].action == DEMO_ACTION_PARKING_BRAKE &&
           course.edges[0].key == INPUT_KEY_SPACE &&
           fabsf(mat_forward(quat_matrix(rotation)).x + 1.0f) < 0.00001f;
}

static bool test_raw_record(const char *path, const char *bytes, size_t size, course_status_t want)
{
    assert(path != NULL && bytes != NULL);
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return false;
    size_t written = fwrite(bytes, 1, size, file);
    int closed = fclose(file);
    course_t course = {0};
    size_t line = 0;
    course_status_t status = course_load(&course, &line, path);
    return written == size && closed == 0 && status == want && line == 1;
}
