/* login.c: binds sign-in to Rover controls and HUD labels. */

#include <assert.h>
#include <stdio.h>

#ifdef NN3D_ROVER_DOGEOS_WEB
#include "nn3d/dogeos_web.h"
#endif
#include "rover.h"

static const dogeos_fixture_config_t LOGIN_CONFIG = {
    .code = "P7K2-M8Q6",
    .address = "0x0000000000000000000000000000000000000001",
    .chain = 6281971,
    .player = "PILOT7"
};

static const struct {
    demo_action_t binding;
    dogeos_fixture_action_t action;
} LOGIN_ACTIONS[] = {
    {DEMO_ACTION_LOGIN_CANCEL, DOGEOS_FIXTURE_CANCEL},
    {DEMO_ACTION_LOGIN_EXPIRE, DOGEOS_FIXTURE_EXPIRE},
    {DEMO_ACTION_LOGIN_DECLINE, DOGEOS_FIXTURE_DECLINE},
    {DEMO_ACTION_LOGIN_ADVANCE, DOGEOS_FIXTURE_ADVANCE}
};

static const char *const LOGIN_NOTICES[] = {
    [DOGEOS_REJECTED] = "DENIED",
    [DOGEOS_CANCELLED] = "CANCELLED",
    [DOGEOS_EXPIRED] = "EXPIRED",
    [DOGEOS_FAILED] = "FAILED",
    [DOGEOS_SIGNED_OUT] = "SIGNED OUT"
};

#ifdef NN3D_ROVER_MATCH
static const char *const LOGIN_PHASES[] = {
    [DOGEOS_MATCH_IDLE] = "SIGNED IN", [DOGEOS_MATCH_CONNECTING] = "JOINING MATCH",
    [DOGEOS_MATCH_JOINED] = "MATCH JOINED", [DOGEOS_MATCH_REFUSED] = "JOIN FAILED"
};
#endif

_Static_assert((int)DEMO_ACTION_COUNT <= (int)INPUT_MAX_ACTIONS, "Input action capacity");

/* Format a live host's public state and current controls. */
static rover_status_t login_live_prompt(char *out, size_t capacity, const rover_login_t *login,
                                        const input_map_t *map);

#ifdef NN3D_ROVER_DOGEOS_DESKTOP
/* Apply a game binding if playing and pump the shared client even while paused. */
static dogeos_status_t login_desktop_step(rover_login_t *login, const input_t *input);
#endif

/* Apply at most one mapped action to the required fixture, with cancel taking precedence. */
static dogeos_status_t login_action(dogeos_fixture_t *fixture, const input_t *input);

/* Drain all events on the game thread. Retain only the text for a closed attempt. */
static rover_status_t login_drain(rover_login_t *login);

/* Return a static label for the first mapped control, or a dash if unbound. */
static const char *login_label(const input_map_t *map, demo_action_t action);

rover_status_t rover_login_init(rover_login_t *login)
{
    if (login == NULL)
        return ROVER_ERR_ARG;
    dogeos_status_t status = dogeos_fixture_init(&login->fixture, &LOGIN_CONFIG);
    if (status != DOGEOS_OK)
        return ROVER_ERR_BOOT;
    login->live = false;
    login->notice = NULL;
    return ROVER_OK;
}

#if defined(NN3D_ROVER_DOGEOS_WEB) || defined(NN3D_ROVER_DOGEOS_DESKTOP)
rover_status_t rover_login_bind(rover_login_t *login, bool join)
{
    if (!login)
        return ROVER_ERR_ARG;
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
    const dogeos_desktop_config_t config = {
        .origin = ROVER_LOGIN_ORIGIN, .pair_path = ROVER_LOGIN_PATH, .chain = ROVER_LOGIN_CHAIN
    };
    dogeos_status_t status = dogeos_desktop_create(&login->desktop, &login->online, &config);
#else
    dogeos_status_t status = dogeos_web_init(&login->online);
#endif
    if (status == DOGEOS_UNAVAILABLE && !join)
        return ROVER_OK;
    if (status != DOGEOS_OK)
        return ROVER_ERR_BOOT;
    login->live = true;
    login->notice = NULL;
#ifdef NN3D_ROVER_MATCH
    if (join) {
        dogeos_match_config_t match = {
            .session = &login->online, .match = ROVER_MATCH_ID,
            .connection = {.carrier = NET_WEBSOCKET, .secure = true}
        };
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
        match.desktop = login->desktop;
        match.connection.origin = ROVER_LOGIN_ORIGIN;
        match.connection.host = ROVER_MATCH_HOST;
        match.connection.port = ROVER_MATCH_PORT;
#endif
        if (dogeos_match_create(&login->match, &match) != DOGEOS_OK) {
            rover_login_deinit(login);
            return ROVER_ERR_BOOT;
        }
    }
#endif
    return ROVER_OK;
}
#endif

void rover_login_deinit(rover_login_t *login)
{
    if (login == NULL)
        return;
    login->notice = NULL;
    if (login->live) {
#ifdef NN3D_ROVER_MATCH
        dogeos_match_destroy(login->match);
        login->match = NULL;
#endif
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
        dogeos_desktop_destroy(login->desktop);
        login->desktop = NULL;
#elif defined(NN3D_ROVER_DOGEOS_WEB)
        dogeos_web_deinit(&login->online);
#endif
        login->live = false;
        return;
    }
    dogeos_fixture_deinit(&login->fixture);
}

rover_status_t rover_login_step(rover_login_t *login, const input_t *input)
{
    if (!login || (!input && !login->live))
        return ROVER_ERR_ARG;
    if (login->live) {
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
        if (login_desktop_step(login, input) != DOGEOS_OK)
            return ROVER_ERR_STEP;
#endif
#ifdef NN3D_ROVER_MATCH
        login->phase = dogeos_match_update(login->match);
#endif
        return login_drain(login);
    }
    dogeos_event_t state = {0};
    if (dogeos_current(&login->fixture.session, &state) != DOGEOS_OK)
        return ROVER_ERR_STEP;
    if (state.kind == DOGEOS_INACTIVE)
        return ROVER_OK;
    dogeos_status_t status = login_action(&login->fixture, input);
    if (status != DOGEOS_OK && status != DOGEOS_UNAVAILABLE)
        return ROVER_ERR_STEP;
    return login_drain(login);
}

rover_status_t rover_login_prompt(char *out, size_t capacity, const rover_login_t *login,
                                  const input_map_t *map)
{
    if (!out || !login || !map)
        return ROVER_ERR_ARG;
    if (capacity == 0)
        return ROVER_ERR_DRAW;
    if (login->live)
        return login_live_prompt(out, capacity, login, map);
    dogeos_event_t state = {0};
    if (dogeos_current(&login->fixture.session, &state) != DOGEOS_OK)
        return ROVER_ERR_DRAW;
    out[0] = '\0';
    if (state.kind == DOGEOS_INACTIVE)
        return ROVER_OK;
    const char *advance = login_label(map, DEMO_ACTION_LOGIN_ADVANCE);
    const char *cancel = login_label(map, DEMO_ACTION_LOGIN_CANCEL);
    const char *expire = login_label(map, DEMO_ACTION_LOGIN_EXPIRE);
    int bytes = 0;
    if (state.kind == DOGEOS_IDLE) {
        const char *notice = login->notice ? login->notice : "DOGEOS";
        bytes = snprintf(out, capacity, "OFFLINE %s   %s CONNECT", notice, advance);
    } else if (state.kind == DOGEOS_PENDING) {
        bytes = snprintf(out, capacity, "OFFLINE WAITING   %s CANCEL", cancel);
    } else if (state.kind == DOGEOS_PAIRING) {
        bytes = snprintf(out, capacity, "OFFLINE %s   %s PAIR   %s CANCEL   %s EXPIRE",
                         state.text, advance, cancel, expire);
    } else if (state.kind == DOGEOS_CONNECTED) {
        const char *decline = login_label(map, DEMO_ACTION_LOGIN_DECLINE);
        bytes = snprintf(out, capacity,
                         "OFFLINE LINKED   %s SIGN   %s DENY   %s CANCEL   %s EXPIRE",
                         advance, decline, cancel, expire);
    } else {
        bytes = snprintf(out, capacity, "OFFLINE %s   %s LOG OUT   %s EXPIRE",
                         state.text, advance, expire);
    }
    return bytes >= 0 && (size_t)bytes < capacity ? ROVER_OK : ROVER_ERR_DRAW;
}

#ifdef NN3D_ROVER_DOGEOS_DESKTOP
static dogeos_status_t login_desktop_step(rover_login_t *login, const input_t *input)
{
    assert(login && login->desktop);
    dogeos_event_t state = {0};
    dogeos_current(&login->online, &state);
    dogeos_status_t status = DOGEOS_OK;
    if (input && input_is_pressed(input, DEMO_ACTION_LOGIN_CANCEL)) {
        if (state.kind == DOGEOS_PENDING || state.kind == DOGEOS_PAIRING)
            status = dogeos_cancel(&login->online, state.request);
    } else if (input && input_is_pressed(input, DEMO_ACTION_LOGIN_ADVANCE)) {
        if (state.kind == DOGEOS_IDLE)
            status = dogeos_begin(&login->online, &state.request);
        else if (state.kind == DOGEOS_SIGNED_IN)
            status = dogeos_logout(&login->online, state.request);
    }
    return status == DOGEOS_OK ? dogeos_desktop_update(login->desktop) : status;
}
#endif

static rover_status_t login_live_prompt(char *out, size_t capacity, const rover_login_t *login,
                                        const input_map_t *map)
{
    assert(out && capacity && login && map);
    dogeos_event_t state = {0};
    dogeos_current(&login->online, &state);
    const char *badge = dogeos_has_item(&login->online, "trail-badge") ? "   TRAIL BADGE" : "";
#ifdef NN3D_ROVER_MATCH
    const char *signed_in = LOGIN_PHASES[login->phase];
#else
    const char *signed_in = "SIGNED IN";
#endif
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
    const char *advance = login_label(map, DEMO_ACTION_LOGIN_ADVANCE);
    const char *cancel = login_label(map, DEMO_ACTION_LOGIN_CANCEL);
    int bytes = 0;
    if (state.kind == DOGEOS_IDLE) {
        const char *notice = login->notice ? login->notice : "DOGEOS";
        bytes = snprintf(out, capacity, "%s   %s SIGN IN", notice, advance);
    } else if (state.kind == DOGEOS_SIGNED_IN) {
        bytes = snprintf(out, capacity, "%s%s   %s LOG OUT", signed_in, badge, advance);
    } else {
        const char *code = state.kind == DOGEOS_PAIRING ? state.text : "WAITING";
        bytes = snprintf(out, capacity, "DOGEOS   %s   %s CANCEL", code, cancel);
    }
#else
    (void)map;
    const char *label = state.kind == DOGEOS_IDLE ? login->notice : signed_in;
    if (state.kind == DOGEOS_PENDING || state.kind == DOGEOS_CONNECTED)
        label = state.kind == DOGEOS_PENDING ? "CONNECTING" : "WALLET LINKED";
    out[0] = '\0';
    if (!label)
        return ROVER_OK;
    int bytes = snprintf(out, capacity, "DOGEOS   %s%s", label, badge);
#endif
    return bytes >= 0 && (size_t)bytes < capacity ? ROVER_OK : ROVER_ERR_DRAW;
}

static dogeos_status_t login_action(dogeos_fixture_t *fixture, const input_t *input)
{
    assert(fixture != NULL);
    assert(input != NULL);
    for (size_t i = 0; i < sizeof(LOGIN_ACTIONS) / sizeof(LOGIN_ACTIONS[0]); ++i) {
        if (input_is_pressed(input, LOGIN_ACTIONS[i].binding))
            return dogeos_fixture_step(fixture, LOGIN_ACTIONS[i].action);
    }
    return DOGEOS_OK;
}

static rover_status_t login_drain(rover_login_t *login)
{
    assert(login != NULL);
    dogeos_t *session = login->live ? &login->online : &login->fixture.session;
    dogeos_event_t event = {0};
    for (size_t i = 0; i <= DOGEOS_QUEUE_CAPACITY; ++i) {
        dogeos_status_t status = dogeos_poll(session, &event);
        if (status == DOGEOS_EMPTY)
            return ROVER_OK;
        if (status != DOGEOS_OK)
            return ROVER_ERR_STEP;
        assert(event.fixture != login->live && event.kind <= DOGEOS_SIGNED_OUT);
        login->notice = LOGIN_NOTICES[event.kind];
    }
    return ROVER_ERR_STEP;
}

static const char *login_label(const input_map_t *map, demo_action_t action)
{
    assert(map != NULL);
    assert(action < DEMO_ACTION_COUNT);
    const char *label = hud_binding_label(map, action);
    return label ? label : "-";
}
