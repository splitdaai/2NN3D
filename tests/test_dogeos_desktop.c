/* Exercise the native host through the public game API. The fixture holds all secrets. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nn3d/dogeos_desktop.h"

#define CHECK(expr) check((expr), #expr, __LINE__)
#define PLAYER "abcdefghijklmnopqrstuvwxyz0123456789ABCDEFG"
#define CODE "ABCDE-FG234"
enum { FRAME_MS = 5, NS_PER_MS = 1000000, FRAME_LIMIT = 9000 };

typedef struct {
    dogeos_t session;
    dogeos_desktop_t *client;
    uint64_t request;
} game_t;

/* Report only the assertion, never a response or credential. */
static void check(bool ok, const char *expression, int line);

/* Advance one simulated frame and return whether the host delivered a notification. */
static bool frame(game_t *game, dogeos_event_t *event);

/* Require a single event with exactly the expected public payload. */
static void expect(game_t *game, dogeos_kind_t kind, const char *text);

/* Start a new attempt after all events from the last one have drained. */
static void begin(game_t *game);

/* Prove that frames and cancellation work while the fixture withholds a response. */
static void cancel_pending(game_t *game);

/* A session check may change the badge without repeating a sign-in event. */
static void check_item(game_t *game, bool initial);

/* Verify the expected session termination without relying on any client secrets. */
static void check_session(game_t *game, bool expiry);

/* Exercise one fixture scenario using normal cancellation and logout. */
static void run(game_t *game, const char *scenario);

/* Reject ambiguous authorities and navigation outside the configured site. */
static void invalid_sites(game_t *game);

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    game_t game = {0};
    invalid_sites(&game);
    dogeos_desktop_config_t config = {
        .origin = argv[1], .pair_path = "/pair", .chain = 1, .manual = true,
        .ca_file = strcmp(argv[3], "untrusted") == 0 ? NULL : argv[2]
    };
    CHECK(dogeos_desktop_create(&game.client, &game.session, &config) == DOGEOS_OK);
    const char *page = dogeos_desktop_page(game.client);
    CHECK(page && !strncmp(page, argv[1], strlen(argv[1])));
    CHECK(!strcmp(page + strlen(argv[1]), "/pair"));
    run(&game, argv[3]);
    dogeos_desktop_destroy(game.client);
    dogeos_event_t state = {0};
    CHECK(dogeos_current(&game.session, &state) == DOGEOS_OK && state.kind == DOGEOS_INACTIVE);
    return EXIT_SUCCESS;
}

static void check(bool ok, const char *expression, int line)
{
    if (!ok) {
        fprintf(stderr, "line %d failed: %s\n", line, expression);
        exit(EXIT_FAILURE);
    }
}

static bool frame(game_t *game, dogeos_event_t *event)
{
    CHECK(game && event);
    CHECK(dogeos_desktop_update(game->client) == DOGEOS_OK);
    dogeos_status_t status = dogeos_poll(&game->session, event);
    CHECK(status == DOGEOS_OK || status == DOGEOS_EMPTY);
    if (status == DOGEOS_OK)
        return true;
#ifdef _WIN32
    Sleep(FRAME_MS);
#else
    struct timespec delay = {.tv_nsec = FRAME_MS * NS_PER_MS};
    nanosleep(&delay, NULL);
#endif
    return false;
}

static void expect(game_t *game, dogeos_kind_t kind, const char *text)
{
    CHECK(game && text);
    dogeos_event_t event = {0};
    for (int i = 0; i < FRAME_LIMIT; ++i) {
        if (!frame(game, &event))
            continue;
        CHECK(event.kind == kind && event.request == game->request);
        CHECK(!event.fixture && !event.chain && !strcmp(event.text, text));
        CHECK(!memcmp(event.text + strlen(text), (char[DOGEOS_TEXT_BYTES]){0},
                      sizeof(event.text) - strlen(text)));
        return;
    }
    CHECK(false);
}

static void begin(game_t *game)
{
    CHECK(game != NULL);
    CHECK(dogeos_begin(&game->session, &game->request) == DOGEOS_OK);
    CHECK(dogeos_desktop_update(game->client) == DOGEOS_OK);
}

static void cancel_pending(game_t *game)
{
    CHECK(game && getchar() == 'S');
    dogeos_event_t event = {0};
    for (int i = 0; i < 5; ++i)
        CHECK(!frame(game, &event));
    CHECK(dogeos_cancel(&game->session, game->request) == DOGEOS_OK);
    expect(game, DOGEOS_CANCELLED, "");
    puts("resume");
    fflush(stdout);
}

static void check_item(game_t *game, bool initial)
{
    expect(game, DOGEOS_SIGNED_IN, PLAYER);
    CHECK(dogeos_has_item(&game->session, "badge") == initial);
    dogeos_event_t event = {0};
    for (int i = 0; i < FRAME_LIMIT && dogeos_has_item(&game->session, "badge") == initial; ++i)
        CHECK(!frame(game, &event));
    CHECK(dogeos_has_item(&game->session, "badge") != initial);
    CHECK(dogeos_logout(&game->session, game->request) == DOGEOS_OK);
    expect(game, DOGEOS_SIGNED_OUT, "");
    CHECK(!dogeos_has_item(&game->session, "badge"));
}

static void check_session(game_t *game, bool expiry)
{
    expect(game, DOGEOS_SIGNED_IN, PLAYER);
    if (expiry) {
        expect(game, DOGEOS_EXPIRED, "");
        return;
    }
    CHECK(dogeos_logout(&game->session, game->request) == DOGEOS_OK);
    expect(game, DOGEOS_SIGNED_OUT, "");
}

static void run(game_t *game, const char *scenario)
{
    CHECK(game && scenario);
    begin(game);
    if (!strcmp(scenario, "failure") || !strcmp(scenario, "untrusted")) {
        expect(game, DOGEOS_FAILED, "");
        return;
    }
    if (!strcmp(scenario, "replace")) {
        cancel_pending(game);
        begin(game);
    }
    expect(game, DOGEOS_PAIRING, CODE);
    if (!strcmp(scenario, "quit")) {
        CHECK(getchar() == 'S');
        return;
    }
    if (!strcmp(scenario, "late")) {
        cancel_pending(game);
        return;
    }
    if (!strcmp(scenario, "shutdown") || !strcmp(scenario, "replace"))
        return;
    if (!strncmp(scenario, "item-", sizeof("item-") - 1)) {
        check_item(game, strcmp(scenario, "item-refresh") != 0);
    } else if (!strcmp(scenario, "success") || !strcmp(scenario, "session-expiry")) {
        check_session(game, !strcmp(scenario, "session-expiry"));
    } else if (!strcmp(scenario, "deny")) {
        expect(game, DOGEOS_REJECTED, "");
    } else if (!strcmp(scenario, "invalid")) {
        expect(game, DOGEOS_FAILED, "");
    } else {
        expect(game, DOGEOS_EXPIRED, "");
    }
}

static void invalid_sites(game_t *game)
{
    static const char *const origins[] = {
        "http://localhost", "https://host@other", "https://", "https://host?key=1",
        "https://host/path", "https://host#fragment", "https://a:65536", "https://a\\b"
    };
    static const char *const paths[] = {"//other", "/a/../b", "/pair?c", "/pair#code", "pair"};
    CHECK(game != NULL);
    dogeos_desktop_config_t config = {.pair_path = "/pair", .chain = 1};
    for (size_t i = 0; i < sizeof(origins) / sizeof(origins[0]); ++i) {
        config.origin = origins[i];
        CHECK(dogeos_desktop_create(&game->client, &game->session, &config) == DOGEOS_ERR_ARG);
    }
    config.origin = "https://host";
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        config.pair_path = paths[i];
        CHECK(dogeos_desktop_create(&game->client, &game->session, &config) == DOGEOS_ERR_ARG);
    }
    CHECK(!game->client);
}
