/* match.c: exercise the private worker, actual WSS client and real server together. */
#include <string.h>
#include <time.h>

#include "nn3d/dogeos_match.h"
#include "packet_test.h"

enum { MATCH_POLLS = 4000, WAIT_NS = 2000000, SETTLE_POLLS = 100 };

typedef struct {
    dogeos_t session;
    dogeos_desktop_t *desktop;
    dogeos_match_t *match;
} fixture_t;

/* Drive one sign-in to admission or refusal. Sign out before the next attempt. */
static void attempt(fixture_t *fixture, dogeos_match_phase_t expected);
/* Pump both clients and drain only public sign-in events. */
static dogeos_match_phase_t pump(fixture_t *fixture);

int main(int argc, char **argv)
{
    CHECK(argc == 5);
    fixture_t fixture = {0};
    dogeos_desktop_config_t site = {
        .origin = argv[1], .pair_path = "/pair", .chain = 1, .ca_file = argv[3], .manual = true
    };
    CHECK(dogeos_desktop_create(&fixture.desktop, &fixture.session, &site) == DOGEOS_OK);
    dogeos_match_config_t cfg = {
        .desktop = fixture.desktop, .session = &fixture.session, .match = "practice",
        .connection = {.host = "127.0.0.1", .port = (uint16_t)strtoul(argv[2], NULL, 10),
                       .origin = argv[1], .carrier = NET_WEBSOCKET, .ca_file = argv[3]}
    };
    CHECK(dogeos_match_create(&fixture.match, &cfg) == DOGEOS_ERR_ARG && !fixture.match);
    cfg.connection.carrier = NET_UDP;
    cfg.connection.secure = true;
    CHECK(dogeos_match_create(&fixture.match, &cfg) == DOGEOS_ERR_ARG && !fixture.match);
    cfg.connection.carrier = NET_WEBSOCKET;
    CHECK(dogeos_match_create(&fixture.match, &cfg) == DOGEOS_OK);
    attempt(&fixture, DOGEOS_MATCH_JOINED);
    attempt(&fixture, DOGEOS_MATCH_REFUSED); /* Disconnect while redemption is stalled. */
    attempt(&fixture, DOGEOS_MATCH_JOINED);  /* A different player reuses the slot. */
    attempt(&fixture, DOGEOS_MATCH_REFUSED); /* HTTP error with a plausible player ID. */
    attempt(&fixture, DOGEOS_MATCH_REFUSED); /* Different identity in the server reply. */
    dogeos_match_destroy(fixture.match);
    cfg.connection.ca_file = argv[4]; /* Only the WSS trust root is wrong. */
    CHECK(dogeos_match_create(&fixture.match, &cfg) == DOGEOS_OK);
    attempt(&fixture, DOGEOS_MATCH_REFUSED);
    dogeos_match_destroy(fixture.match);
    dogeos_desktop_destroy(fixture.desktop);
    return EXIT_SUCCESS;
}

static void attempt(fixture_t *fixture, dogeos_match_phase_t expected)
{
    uint64_t request = 0;
    CHECK(dogeos_begin(&fixture->session, &request) == DOGEOS_OK);
    dogeos_match_phase_t phase = DOGEOS_MATCH_IDLE;
    for (size_t i = 0; i < MATCH_POLLS; i++) {
        phase = pump(fixture);
        if (phase == DOGEOS_MATCH_JOINED || phase == DOGEOS_MATCH_REFUSED)
            break;
    }
    CHECK(phase == expected);
    for (size_t i = 0; i < SETTLE_POLLS; i++)
        CHECK(pump(fixture) == expected);
    CHECK(dogeos_logout(&fixture->session, request) == DOGEOS_OK);
    CHECK(pump(fixture) == DOGEOS_MATCH_IDLE);
}

static dogeos_match_phase_t pump(fixture_t *fixture)
{
    struct timespec delay = {.tv_nsec = WAIT_NS};
    nanosleep(&delay, NULL);
    CHECK(dogeos_desktop_update(fixture->desktop) == DOGEOS_OK);
    dogeos_event_t event = {0};
    while (dogeos_poll(&fixture->session, &event) == DOGEOS_OK)
        CHECK(event.kind == DOGEOS_PAIRING || event.kind == DOGEOS_SIGNED_IN ||
              event.kind == DOGEOS_SIGNED_OUT);
    return dogeos_match_update(fixture->match);
}
