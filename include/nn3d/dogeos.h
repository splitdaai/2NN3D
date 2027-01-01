#ifndef NN_DOGEOS_H
#define NN_DOGEOS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DOGEOS_CODE_MAX = 16,
    DOGEOS_ADDRESS_CHARS = 42,
    DOGEOS_PLAYER_MAX = 64,
    DOGEOS_ITEM_MAX = 32,
    DOGEOS_TEXT_BYTES = DOGEOS_PLAYER_MAX + 1,
    DOGEOS_QUEUE_CAPACITY = 3 /* At most one pairing, connection and sign-in per request. */
};

typedef enum {
    DOGEOS_OK = 0,
    DOGEOS_EMPTY,
    DOGEOS_BUSY,
    DOGEOS_STALE,
    DOGEOS_ERR_ARG,
    DOGEOS_ERR_STATE,
    DOGEOS_ERR_EXHAUSTED,
    DOGEOS_UNAVAILABLE
} dogeos_status_t;

/* Progress runs from PENDING through SIGNED_IN in increasing order. The remaining
 * events close the request. The host can skip intermediate progress notifications. */
typedef enum {
    DOGEOS_INACTIVE = 0,
    DOGEOS_IDLE,
    DOGEOS_PENDING,
    DOGEOS_PAIRING,
    DOGEOS_CONNECTED,
    DOGEOS_SIGNED_IN,
    DOGEOS_REJECTED,
    DOGEOS_CANCELLED,
    DOGEOS_EXPIRED,
    DOGEOS_FAILED,
    DOGEOS_SIGNED_OUT
} dogeos_kind_t;

/* Public display data only. PAIRING carries a code, CONNECTED an EVM address with a
 * nonzero chain, SIGNED_IN a player identifier. Zero all unused fields and text bytes.
 * Codes and player identifiers use ASCII letters, digits, hyphens and underscores.
 * fixture is output only. It marks simulated data, including simulated sign-in. */
typedef struct {
    uint64_t request;
    dogeos_kind_t kind;
    uint32_t chain;
    char text[DOGEOS_TEXT_BYTES];
    bool fixture;
} dogeos_event_t;

/* Caller-owned. Use on the game thread only. Leave fields to this module.
 * An active request survives sign-in until logout or expiry. */
typedef struct {
    dogeos_event_t current;
    size_t count;
    dogeos_event_t events[DOGEOS_QUEUE_CAPACITY];
    char item[DOGEOS_ITEM_MAX + 1];
} dogeos_t;

typedef enum {
    DOGEOS_FIXTURE_ADVANCE,
    DOGEOS_FIXTURE_DECLINE,
    DOGEOS_FIXTURE_CANCEL,
    DOGEOS_FIXTURE_EXPIRE
} dogeos_fixture_action_t;

/* All strings are required, NUL-terminated and borrowed only during initialization. */
typedef struct {
    const char *code;
    const char *address;
    uint32_t chain;
    const char *player;
} dogeos_fixture_config_t;

/* Poll or query session normally. The host owns the remaining fields. */
typedef struct {
    dogeos_t session;
    dogeos_event_t pairing;
    dogeos_event_t wallet;
    dogeos_event_t player;
} dogeos_fixture_t;

/* Initialize required caller storage. NULL returns DOGEOS_ERR_ARG. */
dogeos_status_t dogeos_init(dogeos_t *session);

/* The host must stop delivering updates before clearing caller storage. NULL is harmless. */
void dogeos_deinit(dogeos_t *session);

/* Reserve a request for the host to start. Both pointers are required. Returns BUSY until
 * the previous request ends and its last event is read, ERR_STATE after deinit, or
 * ERR_EXHAUSTED if IDs run out. The output is unchanged on failure. */
dogeos_status_t dogeos_begin(dogeos_t *session, uint64_t *out_request);

/* Copy one host update. Only the offline fixture simulates SIGNED_IN. Other hosts must
 * verify on the server first. NULL or a zero request gives ERR_ARG. For a nonzero request
 * a mismatch gives STALE before payload validation. Invalid data or a supplied fixture flag
 * gives ERR_ARG. Out-of-order updates give ERR_STATE. Closing replaces all unread progress. */
dogeos_status_t dogeos_report(dogeos_t *session, const dogeos_event_t *event);

/* Replace the active player's cosmetic display item without queuing another sign-in.
 * Hosts supply a service-verified identifier or "" to clear it. Require a live, signed-in
 * non-fixture request. The identifier follows the player alphabet, up to DOGEOS_ITEM_MAX. */
dogeos_status_t dogeos_set_item(dogeos_t *session, uint64_t request, const char *item);

/* Query display state only. Authorization remains with the service. False for NULL or empty. */
bool dogeos_has_item(const dogeos_t *session, const char *item);

/* Cancel a pending request locally. Stop the host operation separately. A NULL session or
 * zero ID gives ERR_ARG, a different ID gives STALE, a signed-in session gives ERR_STATE. */
dogeos_status_t dogeos_cancel(dogeos_t *session, uint64_t request);

/* Clear a signed-in session locally. Revoke the server session separately. A NULL session
 * or zero ID gives ERR_ARG, a different ID gives STALE, a pending request gives ERR_STATE. */
dogeos_status_t dogeos_logout(dogeos_t *session, uint64_t request);

/* Copy the oldest event to required caller storage. Returns ERR_ARG on NULL, ERR_STATE
 * after deinit or EMPTY when drained. Leaves the output unchanged unless successful. */
dogeos_status_t dogeos_poll(dogeos_t *session, dogeos_event_t *out);

/* Copy the latest state without draining notifications. IDLE after closure, INACTIVE
 * after deinit. Both have zero request, chain and text. NULL gives ERR_ARG. */
dogeos_status_t dogeos_current(const dogeos_t *session, dogeos_event_t *out);

/* Initialize caller storage with a copy of the offline script. NULL or invalid configuration
 * gives ERR_ARG without changing the fixture. Pair with dogeos_fixture_deinit. */
dogeos_status_t dogeos_fixture_init(dogeos_fixture_t *fixture,
                                    const dogeos_fixture_config_t *config);

/* Clear the offline script and its session. NULL is harmless. */
void dogeos_fixture_deinit(dogeos_fixture_t *fixture);

/* Drive one offline action. NULL or unknown actions give ERR_ARG, inactive storage ERR_STATE.
 * UNAVAILABLE means no change. Drain a closing event before retrying. ADVANCE can also
 * return ERR_EXHAUSTED when no more request IDs are available. */
dogeos_status_t dogeos_fixture_step(dogeos_fixture_t *fixture, dogeos_fixture_action_t action);

#endif /* NN_DOGEOS_H */
