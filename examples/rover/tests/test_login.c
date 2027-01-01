/* Check Rover's course bindings, event draining and offline recovery labels. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rover.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "Line %d failed: %s\n", __LINE__, #condition); \
    exit(EXIT_FAILURE); \
} } while (0)

static input_t input;
static rover_login_t login;

/* Load the shipped edges and move the advance key before the first frame. */
static void test_bindings(const char *path);

/* Tap a physical control for one frame and check the resulting HUD. */
static void test_tap(input_key_t key, const char *label);

/* Present two updates together, then let a failed request close the prompt. */
static void test_reports(void);

/* Only this game's equipped item decorates the signed-in HUD. */
static void test_badge(void);

/* Check the offline marker and a fragment of the live label. */
static void test_prompt(const char *label);

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    test_bindings(argv[1]);
    CHECK(rover_login_init(&login) == ROVER_OK);
    test_tap(INPUT_KEY_1, "5 CONNECT");
    test_tap(INPUT_PAD_UP, "5 CONNECT");
    test_tap(INPUT_KEY_5, "5 PAIR");
    test_tap(INPUT_PAD_DOWN, "CANCELLED");
    test_tap(INPUT_PAD_RIGHT, "5 PAIR");
    test_tap(INPUT_PAD_RIGHT, "5 SIGN");
    test_tap(INPUT_PAD_LEFT, "DENIED");
    test_tap(INPUT_KEY_5, "4 EXPIRE");
    test_tap(INPUT_PAD_UP, "EXPIRED");
    test_reports();
    rover_login_deinit(&login);
    test_badge();
    return EXIT_SUCCESS;
}

static void test_bindings(const char *path)
{
    static course_t course;
    size_t line = 0;
    CHECK(course_load(&course, &line, path) == COURSE_OK);
    for (size_t i = 0; i < course.edge_count; ++i) {
        input_edge_bind_t *edge = &course.edges[i];
        if (edge->action == DEMO_ACTION_LOGIN_ADVANCE && edge->key == INPUT_KEY_1)
            edge->key = INPUT_KEY_5;
    }
    input_map_t map = {.edges = course.edges, .edge_count = course.edge_count};
    CHECK(input_init(&input, map) == INPUT_OK);
}

static void test_tap(input_key_t key, const char *label)
{
    if (key >= INPUT_PAD_SOUTH) {
        input_feed_pad_button(&input, key, true);
        input_feed_pad_button(&input, key, false);
    } else {
        input_feed_key(&input, (size_t)key, true);
        input_feed_key(&input, (size_t)key, false);
    }
    CHECK(rover_login_step(&login, &input) == ROVER_OK);
    input_end_frame(&input);
    test_prompt(label);
}

static void test_reports(void)
{
    dogeos_t *session = &login.fixture.session;
    CHECK(dogeos_fixture_step(&login.fixture, DOGEOS_FIXTURE_ADVANCE) == DOGEOS_OK);
    CHECK(dogeos_fixture_step(&login.fixture, DOGEOS_FIXTURE_ADVANCE) == DOGEOS_OK);
    CHECK(rover_login_step(&login, &input) == ROVER_OK);
    test_prompt("LINKED");
    dogeos_event_t event = {0};
    CHECK(dogeos_poll(session, &event) == DOGEOS_EMPTY);
    CHECK(dogeos_current(session, &event) == DOGEOS_OK);
    dogeos_event_t failed = {.request = event.request, .kind = DOGEOS_FAILED};
    CHECK(dogeos_report(session, &failed) == DOGEOS_OK);
    CHECK(rover_login_step(&login, &input) == ROVER_OK);
    test_prompt("FAILED");
    test_tap(INPUT_KEY_5, "5 PAIR");
}

static void test_badge(void)
{
    char text[HUD_MAX_CHARS + 1] = {0};
    dogeos_event_t player = {.kind = DOGEOS_SIGNED_IN, .text = "player"};
    login.live = true;
    CHECK(dogeos_init(&login.online) == DOGEOS_OK);
    CHECK(dogeos_begin(&login.online, &player.request) == DOGEOS_OK);
    CHECK(dogeos_report(&login.online, &player) == DOGEOS_OK);
    CHECK(dogeos_set_item(&login.online, player.request, "trail-badge") == DOGEOS_OK);
    CHECK(rover_login_prompt(text, sizeof(text), &login, &input.map) == ROVER_OK);
    CHECK(strstr(text, "SIGNED IN") && strstr(text, "TRAIL BADGE"));
    CHECK(dogeos_set_item(&login.online, player.request, "other-item") == DOGEOS_OK);
    CHECK(rover_login_prompt(text, sizeof(text), &login, &input.map) == ROVER_OK);
    CHECK(strstr(text, "SIGNED IN") && !strstr(text, "TRAIL BADGE"));
    dogeos_deinit(&login.online);
}

static void test_prompt(const char *label)
{
    char text[HUD_MAX_CHARS + 1] = {0};
    CHECK(rover_login_prompt(text, sizeof(text), &login, &input.map) == ROVER_OK);
    CHECK(strstr(text, "OFFLINE") != NULL && strstr(text, label) != NULL);
}
