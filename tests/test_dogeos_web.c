/* Exercise the page boundary with actual Wasm storage and a simulated host. */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/dogeos_web.h"

#define CHECK(expr) test_check((expr), #expr, __LINE__)

/* Each page reason must produce its own public notification in the right phase. */
static const struct {
    const char *reason;
    dogeos_kind_t expected;
    bool signed_in;
} TEST_FINISHES[] = {
    {"rejected", DOGEOS_REJECTED, false},
    {"failed", DOGEOS_FAILED, false},
    {"expired", DOGEOS_EXPIRED, true},
    {"logout", DOGEOS_SIGNED_OUT, true}
};

/* Install the page host for this module. */
extern void test_install(void);

/* Return nonzero if cancelling prevents retry until the next poll. */
extern int test_cancel(void);

/* Finish a fresh ticket using the required borrowed reason. Zero means a refused update. */
extern int test_finish(const char *reason, bool signed_in);

/* Retry, reject stale and malformed data, then report two stack-backed strings. */
extern int test_sign_in(void);

/* Verify that old closures cannot begin or finish sessions after rebinding. */
extern int test_reuse(void);

/* On failure print the required borrowed expression, then stop even in Release builds. */
static void test_check(bool passed, const char *expression, size_t line);

int main(void)
{
    dogeos_t session = {0};
    dogeos_t other = {0};
    dogeos_event_t event = {0};
    CHECK(dogeos_web_init(&session) == DOGEOS_UNAVAILABLE);
    test_install();
    CHECK(dogeos_web_init(&session) == DOGEOS_OK);
    CHECK(dogeos_web_init(&other) == DOGEOS_UNAVAILABLE);
    for (size_t i = 0; i < sizeof(TEST_FINISHES) / sizeof(TEST_FINISHES[0]); ++i) {
        CHECK(test_finish(TEST_FINISHES[i].reason, TEST_FINISHES[i].signed_in));
        CHECK(dogeos_poll(&session, &event) == DOGEOS_OK);
        CHECK(event.kind == TEST_FINISHES[i].expected && !event.fixture);
    }
    CHECK(test_cancel());
    CHECK(dogeos_poll(&session, &event) == DOGEOS_OK);
    CHECK(event.kind == DOGEOS_CANCELLED);
    uint64_t cancelled = event.request;
    CHECK(test_sign_in());
    CHECK(dogeos_poll(&session, &event) == DOGEOS_OK);
    CHECK(event.kind == DOGEOS_CONNECTED && event.chain == 1 && !event.fixture);
    CHECK(strcmp(event.text, "0xaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == 0);
    uint64_t connected = event.request;
    CHECK(connected != cancelled);
    CHECK(dogeos_poll(&session, &event) == DOGEOS_OK);
    CHECK(event.kind == DOGEOS_SIGNED_IN && event.request == connected);
    CHECK(strcmp(event.text, "player_7") == 0);
    CHECK(dogeos_has_item(&session, "item_1"));
    dogeos_web_deinit(&session);
    CHECK(dogeos_web_init(&session) == DOGEOS_OK);
    CHECK(test_reuse());
    dogeos_web_deinit(&session);
    return EXIT_SUCCESS;
}

static void test_check(bool passed, const char *expression, size_t line)
{
    if (passed)
        return;
    fprintf(stderr, "line %zu: %s\n", line, expression);
    exit(EXIT_FAILURE);
}
