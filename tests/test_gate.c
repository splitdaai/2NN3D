/* test_gate.c: checkpoint text and swept crossings from any direction. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nn3d/flight.h"
#include "nn3d/gate.h"
#include "nn3d/path.h"
#include "test.h"

enum { GATE_TEST_CAPACITY = 4 };
static const double GATE_TEST_EPS_S = 1e-6;

/* A course with its own storage. */
typedef struct {
    gate_t gates[GATE_TEST_CAPACITY];
    gate_course_t course;
} gate_test_t;

/* Point a course of radius 5 at the fixture's storage. */
static void test_gate_make(gate_test_t *test);

/* Read text that must be valid, then return to the start line. */
static void test_gate_text(gate_test_t *test, const char *text);

/* Move for one second and require the next gate to be this index afterward. */
static void test_gate_move(const gate_test_t *test, gate_run_t *run, gate_move_t move,
                           size_t next);

/* Reading must fail on this line and keep the previous course. */
static void test_gate_refuses(const char *text, gate_status_t expect, size_t line);

/* Check comments, line endings, facing lengths, counts and capacity. */
static void test_gate_reads(void);

/* Check every kind of malformed text and its line number. */
static void test_gate_errors(void);

/* Check missing, oversized and valid files. */
static void test_gate_files(const char *dir);

/* Check invalid storage, moves and progress. */
static void test_gate_args(void);

/* Invalid moves and progress must preserve the gate index and both clocks. */
static void test_gate_invalid_moves(void);

/* Check the center, rim, a near miss, no motion and motion along the plane. */
static void test_gate_hits(void);

/* An arriving endpoint counts once. Reverse travel never counts. */
static void test_gate_endpoints(void);

/* Gates count in order, including several in one move and a repeated gate. */
static void test_gate_order(void);

/* Check turned, tilted and vertical gates, and a course that doubles back. */
static void test_gate_facings(void);

/* Check split and finish times, a finished run and a restart. */
static void test_gate_times(void);

/* Fly the engine's controller through a fast course that doubles back. */
static void test_gate_flight(void);

void test_gate_run(const char *dir)
{
    test_gate_reads();
    test_gate_errors();
    test_gate_files(dir);
    test_gate_args();
    test_gate_invalid_moves();
    test_gate_hits();
    test_gate_endpoints();
    test_gate_order();
    test_gate_facings();
    test_gate_times();
    test_gate_flight();
}

static void test_gate_make(gate_test_t *test)
{
    *test = (gate_test_t){0};
    test->course = (gate_course_t){
        .gates = test->gates, .capacity = GATE_TEST_CAPACITY, .radius_m = 5
    };
}

static void test_gate_text(gate_test_t *test, const char *text)
{
    size_t line = 9;
    test_gate_make(test);
    test_check(gate_read(&test->course, &line, text, strlen(text)) == GATE_OK && line == 0,
               "gate text loads");
}

static void test_gate_move(const gate_test_t *test, gate_run_t *run, gate_move_t move,
                           size_t next)
{
    move.dt_s = 1;
    test_check(gate_advance(&test->course, run, move) == GATE_OK, "a move advances");
    if (!test_check(run->next == next, "a move passes the expected gates"))
        fprintf(stderr, "  next gate %zu, expected %zu\n", run->next, next);
}

static void test_gate_refuses(const char *text, gate_status_t expect, size_t line)
{
    gate_test_t test;
    size_t at = 0;
    test_gate_text(&test, "gate 1 2 3 0 0 -1\ngate 4 5 6 1 0 0\n");
    gate_test_t before = test;
    gate_status_t status = gate_read(&test.course, &at, text, strlen(text));
    if (!test_check(status == expect && at == line, "bad gate text names its line"))
        fprintf(stderr, "  status %d line %zu for %s\n", (int)status, at, text);
    test_check(memcmp(test.gates, before.gates, sizeof(test.gates)) == 0 &&
               test.course.count == before.course.count, "bad gate text keeps the course");
    test_check(gate_message(status)[0] != '\0', "a gate error has a message");
}

static void test_gate_reads(void)
{
    gate_test_t test;
    test_gate_text(&test, "# start\r\n\r\n gate 1 2.5 -3  0 0 -9 # fast\r\n\tgate 4 5 6 3 0 4");
    test_check(test.course.count == 2, "comments and blank lines hold no gates");
    test_check(vec_near(test.gates[0].center, vec_make(1, 2.5f, -3), 0) &&
               vec_near(test.gates[0].facing, vec_make(0, 0, -1), 1e-6f), "a gate has a pose");
    test_check(vec_near(test.gates[1].facing, vec_make(0.6f, 0, 0.8f), 1e-6f),
               "a facing may have any length");

    static const char three[] = "gate 0 0 0 0 0 1\ngate 0 0 1 0 0 1\ngate 0 0 2 0 0 1\n";
    size_t line = 0;
    test_gate_make(&test);
    test.course.expected = 3;
    test_check(gate_read(&test.course, &line, three, strlen(three)) == GATE_OK,
               "an exact count loads");
    test.course.expected = 4;
    test_check(gate_read(&test.course, &line, three, strlen(three)) == GATE_ERR_COUNT &&
               line == 4 && test.course.count == 3, "missing gates name the line after the text");
    test.course.expected = 2;
    test_check(gate_read(&test.course, &line, three, strlen(three)) == GATE_ERR_CAPACITY &&
               line == 3, "an extra gate names its line");
    test_check(gate_read(&test.course, NULL, three, strlen(three)) == GATE_ERR_CAPACITY,
               "the line is optional");
}

static void test_gate_errors(void)
{
    static const char five[] = "gate 0 0 0 0 0 1\ngate 0 0 0 0 0 1\ngate 0 0 0 0 0 1\n"
                               "gate 0 0 0 0 0 1\ngate 0 0 0 0 0 1\n";
    test_gate_refuses("", GATE_ERR_COUNT, 1);
    test_gate_refuses("# only a comment\n", GATE_ERR_COUNT, 2);
    test_gate_refuses(five, GATE_ERR_CAPACITY, 5);
    test_gate_refuses("gate 0 0 0 0 0 1\nring 0 0 0 0 0 1\n", GATE_ERR_RECORD, 2);
    test_gate_refuses("gates 0 0 0 0 0 1\n", GATE_ERR_RECORD, 1);
    test_gate_refuses("\n\ngate 0 0 0\n", GATE_ERR_VALUE, 3);
    test_gate_refuses("gate 0 0 0 0 0 1 2\n", GATE_ERR_VALUE, 1);
    test_gate_refuses("gate 0 0 0m 0 0 1\n", GATE_ERR_VALUE, 1);
    test_gate_refuses("gate nan 0 0 0 0 1\n", GATE_ERR_VALUE, 1);
    test_gate_refuses("gate 0 1e99 0 0 0 1\n", GATE_ERR_VALUE, 1);
    test_gate_refuses("gate 0 0 0 0 0 0\n", GATE_ERR_VALUE, 1);
    test_gate_refuses("gate 0 0 0 0 0 -0.000001\n", GATE_ERR_VALUE, 1);
    test_gate_refuses("gate 0 0 0 1e30 1e30 0\n", GATE_ERR_VALUE, 1);

    gate_test_t test;
    size_t line = 0;
    static const char zero[] = "gate 0 0 0 0 0 1\0 2\n";
    test_gate_make(&test);
    test_check(gate_read(&test.course, &line, zero, sizeof(zero) - 1) == GATE_ERR_VALUE &&
               line == 1, "gate text holds no zero bytes");
    static const char record[] = "gate 0 0 0 0 0 1";
    char wide[GATE_LINE_BYTES + 1];
    memset(wide, ' ', sizeof(wide));
    memcpy(wide, record, sizeof(record) - 1);
    test_check(gate_read(&test.course, &line, wide, GATE_LINE_BYTES) == GATE_OK &&
               line == 0 && test.course.count == 1, "a line at the byte limit loads");
    test_check(gate_read(&test.course, &line, wide, sizeof(wide)) == GATE_ERR_SIZE && line == 1,
               "a gate line has a limit");
}

static void test_gate_files(const char *dir)
{
    char path[PATH_BYTES];
    gate_test_t test;
    size_t line = 0;
    test_gate_make(&test);
    if (!test_check(test_path(path, dir, "gates.txt"), "gate path fits"))
        return;
    remove(path);
    test_check(gate_read_file(&test.course, &line, path) == GATE_ERR_IO && line == 0,
               "a missing gate file fails");
    test_check(test_write_text(path, "gate 1 2 3 0 0 -1\noops\n") &&
               gate_read_file(&test.course, &line, path) == GATE_ERR_RECORD && line == 2,
               "a bad gate file names its line");
    test_check(test_write_text(path, "gate 1 2 3 0 0 -1\n") &&
               gate_read_file(&test.course, &line, path) == GATE_OK && line == 0 &&
               test.course.count == 1, "a gate file loads");
    static const char last[] = "gate 4 5 6 0 0 1";
    FILE *file = fopen(path, "wb");
    if (test_check(file != NULL, "gate file opens")) {
        for (size_t i = sizeof(last) - 1; i < GATE_TEXT_BYTES; i++)
            fputc('\n', file);
        fputs(last, file);
        fclose(file);
        test_check(gate_read_file(&test.course, &line, path) == GATE_OK && line == 0 &&
                   test.course.count == 1 && test.gates[0].center.x == 4,
                   "a file at the byte limit loads through its last byte");
    }
    file = fopen(path, "ab");
    if (test_check(file != NULL, "gate file reopens")) {
        fputc('\n', file);
        fclose(file);
        test_check(gate_read_file(&test.course, &line, path) == GATE_ERR_SIZE &&
                   test.course.count == 1, "a gate file has a limit");
    }
    remove(path);
}

static void test_gate_args(void)
{
    static const char text[] = "gate 0 0 0 0 0 1\n";
    gate_test_t test;
    gate_run_t run = {0};
    gate_move_t move = {.to = {.z = 1}, .dt_s = 1};
    test_gate_make(&test);
    test_check(gate_advance(&test.course, &run, move) == GATE_ERR_ARG, "a run needs gates");
    test_check(!gate_is_finished(&test.course, &run) && !gate_is_finished(NULL, NULL),
               "an empty course has no finish");
    test_check(gate_read(NULL, NULL, text, strlen(text)) == GATE_ERR_ARG &&
               gate_read(&test.course, NULL, NULL, 1) == GATE_ERR_ARG &&
               gate_read_file(&test.course, NULL, NULL) == GATE_ERR_ARG, "reading needs input");
    test.course.radius_m = 0;
    test_check(gate_read(&test.course, NULL, text, strlen(text)) == GATE_ERR_ARG,
               "a gate needs a radius");
    test_gate_make(&test);
    test.course.expected = GATE_TEST_CAPACITY + 1;
    test_check(gate_read(&test.course, NULL, text, strlen(text)) == GATE_ERR_ARG,
               "the expected gates must fit");

    test_gate_text(&test, text);
    gate_restart(NULL);
    test_check(gate_advance(&test.course, NULL, move) == GATE_ERR_ARG, "a move needs a run");
}

static void test_gate_invalid_moves(void)
{
    gate_test_t test;
    test_gate_text(&test, "gate 0 0 -1 0 0 1\ngate 0 0 0 0 0 1\n");
    const struct {
        size_t next;
        gate_move_t move;
        const char *label;
    } cases[] = {
        {1, {{.z = -1}, {.z = 1}, -1}, "time runs forward"},
        {1, {{.z = -1}, {.z = 1}, NAN}, "time is finite"},
        {1, {{.x = NAN}, {.z = 1}, 1}, "a move starts at a finite point"},
        {1, {{.z = -1}, {.x = NAN}, 1}, "a move ends at a finite point"},
        {test.course.count + 1, {{.z = -1}, {.z = 1}, 1}, "progress cannot exceed the count"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        gate_run_t run = {.next = cases[i].next, .elapsed_s = 2, .gate_s = 1};
        test_check(gate_advance(&test.course, &run, cases[i].move) == GATE_ERR_ARG,
                   cases[i].label);
        test_check(run.next == cases[i].next && run.elapsed_s == 2 && run.gate_s == 1,
                   "a refused move preserves progress and times");
    }
}

static void test_gate_hits(void)
{
    gate_test_t test;
    test_gate_text(&test, "gate 0 10 0 0 0 -1\n");
    const struct {
        vec3_t from;
        vec3_t to;
        size_t next;
    } moves[] = {
        {{0, 10, 500}, {0, 10, -500}, 1},    /* Straight through at any speed. */
        {{5, 10, 1}, {5, 10, -1}, 1},        /* On the rim. */
        {{5.01f, 10, 1}, {5.01f, 10, -1}, 0},
        {{3.6f, 13.6f, 1}, {3.6f, 13.6f, -1}, 0}, /* In the disc's square but not the disc. */
        {{-20, 10, 10}, {20, 10, -10}, 1},   /* Diagonal through the center. */
        {{0, 10, 10}, {40, 10, -10}, 0},     /* Diagonal past the rim. */
        {{0, 10, 5}, {0, 10, 1}, 0},         /* Stops short. */
        {{0, 10, -1}, {0, 10, -5}, 0},       /* Starts past it. */
        {{0, 10, 1}, {0, 10, 1}, 0},         /* No motion. */
        {{0, 10, 0}, {0, 10, 0}, 0},         /* No motion on the plane. */
        {{-9, 10, 0}, {9, 10, 0}, 0}         /* Along the plane. */
    };
    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); i++) {
        gate_run_t run = {0};
        test_gate_move(&test, &run, (gate_move_t){moves[i].from, moves[i].to, 0}, moves[i].next);
    }
}

static void test_gate_endpoints(void)
{
    static const vec3_t behind = {.z = 1};
    static const vec3_t on = {0};
    static const vec3_t past = {.z = -1};
    gate_test_t test;
    /* The same disc twice, so a double count would pass the second gate. */
    test_gate_text(&test, "gate 0 0 0 0 0 -1\ngate 0 0 0 0 0 -1\n");
    gate_run_t run = {0};
    test_gate_move(&test, &run, (gate_move_t){past, behind, 0}, 0);
    test_gate_move(&test, &run, (gate_move_t){behind, on, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){on, on, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){on, past, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){past, on, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){on, behind, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){behind, past, 0}, 2);
}

static void test_gate_order(void)
{
    gate_test_t test;
    gate_move_t through = {.from = {.z = 10}, .to = {.z = -30}};
    test_gate_text(&test, "gate 0 0 0 0 0 -1\ngate 0 0 -10 0 0 -1\ngate 0 0 -20 0 0 -1\n");
    gate_run_t run = {0};
    test_gate_move(&test, &run, through, 3);
    test_check(gate_is_finished(&test.course, &run), "one fast move can finish");
    run = (gate_run_t){0};
    test_gate_move(&test, &run, (gate_move_t){{.z = -5}, {.z = -30}, 0}, 0);

    test_gate_text(&test, "gate 0 0 -10 0 0 -1\ngate 0 0 0 0 0 -1\n");
    run = (gate_run_t){0};
    test_gate_move(&test, &run, through, 1);
    test_gate_move(&test, &run, through, 2);

    test_gate_text(&test, "gate 0 0 0 0 0 -1\ngate 0 0 0 0 0 -1\n");
    run = (gate_run_t){0};
    test_gate_move(&test, &run, through, 1);
    test_gate_move(&test, &run, through, 2);
}

static void test_gate_facings(void)
{
    gate_test_t test;
    gate_run_t run = {0};
    /* Out along -Z, right, back along +Z past the start, then straight up. */
    test_gate_text(&test, "gate 0 0 -50 0 0 -1\ngate 20 0 -60 1 0 0\n"
                          "gate 40 0 30 0 0 1\ngate 40 20 40 0 1 0\n");
    test_gate_move(&test, &run, (gate_move_t){{0}, {.z = -60}, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){{40, 0, -60}, {0, 0, -60}, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){{0, 0, -60}, {40, 0, -60}, 0}, 2);
    test_gate_move(&test, &run, (gate_move_t){{40, 0, -60}, {40, 0, 40}, 0}, 3);
    test_gate_move(&test, &run, (gate_move_t){{40, 0, 40}, {40, 30, 40}, 0}, 4);

    /* Tilted 45 degrees, only crossing along the facing counts. The rim is tilted too. */
    test_gate_text(&test, "gate 0 0 0 0 1 -1\n");
    run = (gate_run_t){0};
    test_gate_move(&test, &run, (gate_move_t){{0, 5, 1}, {0, -5, 1}, 0}, 0);
    test_gate_move(&test, &run, (gate_move_t){{0, 4, 9}, {0, 4, -9}, 0}, 0);
    test_gate_move(&test, &run, (gate_move_t){{0, 3, 9}, {0, 3, -9}, 0}, 1);

    /* There and back through one place, with the return gate facing home. */
    test_gate_text(&test, "gate 0 0 0 0 0 -1\ngate 0 0 0 0 0 1\n");
    run = (gate_run_t){0};
    test_gate_move(&test, &run, (gate_move_t){{.z = 5}, {.z = -5}, 0}, 1);
    test_gate_move(&test, &run, (gate_move_t){{.z = -5}, {.z = 5}, 0}, 2);
}

static void test_gate_times(void)
{
    gate_test_t test;
    gate_run_t run = {0};
    test_gate_text(&test, "gate 0 0 -10 0 0 -1\ngate 0 0 -35 0 0 -1\n");
    gate_move_t move = {.to = {.z = -20}, .dt_s = 2};
    test_check(gate_advance(&test.course, &run, move) == GATE_OK &&
               fabs(run.gate_s - 1) < GATE_TEST_EPS_S && run.elapsed_s == 2,
               "a gate is timed within its step");
    test_check(!gate_is_finished(&test.course, &run), "the last gate remains");
    move = (gate_move_t){.from = {.z = -20}, .to = {.z = -40}, .dt_s = 2};
    test_check(gate_advance(&test.course, &run, move) == GATE_OK &&
               gate_is_finished(&test.course, &run) && fabs(run.gate_s - 3.5) < GATE_TEST_EPS_S &&
               run.elapsed_s == run.gate_s, "the clock stops at the finish");
    gate_run_t finished = run;
    test_check(gate_advance(&test.course, &run, move) == GATE_OK && run.next == finished.next &&
               run.elapsed_s == finished.elapsed_s, "a finished run no longer changes");
    gate_restart(&run);
    test_check(run.next == 0 && run.elapsed_s == 0 && run.gate_s == 0, "a restart begins again");
    move = (gate_move_t){.to = {.z = -20}};
    test_check(gate_advance(&test.course, &run, move) == GATE_OK && run.next == 1 &&
               run.gate_s == 0, "a move without time still passes a gate");
}

static void test_gate_flight(void)
{
    gate_test_t test;
    flight_t flight = {0};
    flight_cfg_t cfg = {
        .tuning = {.boost_mps = 600, .boost_mps2 = 6000, .yaw_rad_s = 3.14159265f}
    };
    gate_run_t run = {0};
    /* At 10 m a step, few steps end near a gate. A half turn at this speed is 382 m wide. */
    test_gate_text(&test, "gate 0 0 -203 0 0 -1\ngate -381.9 0 -203 0 0 1\n");
    test.course.radius_m = 40;
    test_check(flight_init(&flight, &cfg) == FLIGHT_OK, "a course has a craft");
    for (size_t i = 0; i < 240 && !gate_is_finished(&test.course, &run); i++) {
        flight_command_t command = {.boost = true, .turn = run.next == 1 ? 1 : 0};
        flight_path_t path = {0};
        test_check(flight_latch(&flight, &command) == FLIGHT_OK &&
                   flight_step(&flight, &path, 1.0f / 60) == FLIGHT_OK, "the craft flies");
        gate_move_t move = {.from = path.from, .to = path.to, .dt_s = 1.0f / 60};
        test_check(gate_advance(&test.course, &run, move) == GATE_OK, "the craft's line counts");
    }
    test_check(gate_is_finished(&test.course, &run), "the craft doubles back to the finish");
    test_check(run.elapsed_s > 1.2 && run.elapsed_s < 1.6, "the finish takes a plausible time");
}
