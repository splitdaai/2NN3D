/* entry.c: owns the process entry point and feeds platform events to the game.
 *
 * Deviation: the SDL_App* names, signatures, and void *appstate below are
 * SDL's main-callback contract, not this module's. This file adapts them
 * to the game_* functions and holds no other logic. */

#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <assert.h>
#include <math.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/em_js.h>
#endif

#include "nn3d/entry.h"
#include "nn3d/game.h"
#include "nn3d/runner.h"
#include "nn3d/vec.h"
#include "runner_internal.h"

/* input_key_t reuses SDL's scancode numbering, so a scancode is passed
 * through unchanged. These pin the assumption at compile time. */
_Static_assert((int)INPUT_KEY_COUNT >= (int)SDL_SCANCODE_COUNT, "key table too small");
_Static_assert((int)INPUT_KEY_A == (int)SDL_SCANCODE_A, "key numbering");
_Static_assert((int)INPUT_KEY_Z == (int)SDL_SCANCODE_Z, "key numbering");
_Static_assert((int)INPUT_KEY_0 == (int)SDL_SCANCODE_0, "key numbering");
_Static_assert((int)INPUT_KEY_ESCAPE == (int)SDL_SCANCODE_ESCAPE, "key numbering");
_Static_assert((int)INPUT_KEY_SPACE == (int)SDL_SCANCODE_SPACE, "key numbering");
_Static_assert((int)INPUT_KEY_F1 == (int)SDL_SCANCODE_F1, "key numbering");
_Static_assert((int)INPUT_KEY_F12 == (int)SDL_SCANCODE_F12, "key numbering");
_Static_assert((int)INPUT_KEY_UP == (int)SDL_SCANCODE_UP, "key numbering");
_Static_assert((int)INPUT_KEY_LCTRL == (int)SDL_SCANCODE_LCTRL, "key numbering");
_Static_assert((int)INPUT_KEY_RALT == (int)SDL_SCANCODE_RALT, "key numbering");

/* SDL owns one application per process. Only events from its selected pad count. */
static SDL_Gamepad *entry_pad;
static bool entry_pad_started;
static bool entry_unfocused;
static bool entry_hidden;
static const float ENTRY_AXIS_NEGATIVE = 32768.0f;
static const float ENTRY_AXIS_POSITIVE = 32767.0f;

_Static_assert(SDL_GAMEPAD_AXIS_LEFTX == 0, "stick numbering");
_Static_assert(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER + 1 == INPUT_PAD_AXES, "trigger numbering");
_Static_assert(SDL_GAMEPAD_BUTTON_SOUTH == 0, "button numbering");
_Static_assert(SDL_GAMEPAD_BUTTON_DPAD_RIGHT == INPUT_PAD_RIGHT - INPUT_PAD_SOUTH,
               "direction numbering");

/* Samples a new connection. On handoff, ignore buttons held before taking control. */
static void entry_open_pad(input_t *in, SDL_JoystickID id, bool added);

/* A second controller may already have sent its add event while the first was active. */
static void entry_next_pad(input_t *in, SDL_JoystickID removed);

/* SDL can store the first analog value without sending a motion event. Sample before
 * the frame too. Unchanged values skip the response curve in core. */
static void entry_sample_axes(input_t *in);

/* Normalizes the signed integer without losing either endpoint. */
static void entry_axis(input_t *in, int axis, Sint16 value);

/* Compares the event's instance id with the currently open device. */
static bool entry_is_selected(SDL_JoystickID id);

/* Maps a game status onto SDL's continue, success, or failure. */
static SDL_AppResult entry_result(game_status_t status);

/* Records one platform event in the game's input. in may be NULL. */
static void entry_feed(input_t *in, const SDL_Event *event);

/* Routes pad events to the active device. Input may be NULL. */
static void entry_feed_pad(input_t *in, const SDL_Event *event);

/* Records a key change. Auto-repeat is dropped so edges fire once. */
static void entry_feed_key(input_t *in, const SDL_KeyboardEvent *key);

SDL_AppResult SDL_AppInit(void **appstate, int argc, char *argv[])
{
    *appstate = NULL;
    entry_unfocused = false;
    entry_hidden = false;
    if (runner_parse(&argc, argv) != RUNNER_OK)
        return SDL_APP_FAILURE;
    game_t *game = NULL;
    game_status_t status = game_create(&game, argc, argv);

    *appstate = game;
    if (status == GAME_OK && !runner_requested())
        entry_pad_started = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    return entry_result(status);
}

/* SDL pumps events on the main thread between iterations, so the game's
 * input is not touched concurrently with game_frame. */
SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event)
{
    if (runner_requested())
        return event->type == SDL_EVENT_QUIT ? SDL_APP_FAILURE : SDL_APP_CONTINUE;
    entry_feed(game_input(appstate), event);
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void *appstate)
{
    game_t *game = appstate;
    if (entry_pad != NULL)
        entry_sample_axes(game_input(game));
    game_status_t status = runner_requested() ? runner_frame(game) : game_frame(game);

    input_end_frame(game_input(game));
    return entry_result(status);
}

void SDL_AppQuit(void *appstate, SDL_AppResult result)
{
    (void)result;
    if (entry_pad != NULL) {
        SDL_CloseGamepad(entry_pad);
        entry_pad = NULL;
    }
    if (entry_pad_started) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        entry_pad_started = false;
    }
    runner_deinit();
    game_destroy(appstate);
}

#ifdef __EMSCRIPTEN__
/* One-shot browser effects own their expiry. Avoid a delayed SDL stop on a removed
 * device. SDL instance IDs are not browser indices, so decline ambiguous requests. */
EM_JS(int, entry_web_rumble, (float low, float high, unsigned ms), {
    try {
        const pads = Array.from(navigator.getGamepads()).filter(p => p && p.connected);
        if (pads.length !== 1)
            return 0;
        const motor = pads[0].vibrationActuator;
        const effect = "dual-rumble";
        if (!motor || !motor.playEffect || (motor.effects && !motor.effects.includes(effect)))
            return 0;
        const request = !low && !high && motor.reset ? motor.reset() :
            motor.playEffect(effect, {
                duration: ms >>> 0, strongMagnitude: low, weakMagnitude: high
            });
        Promise.resolve(request).catch(() => {});
        return 1;
    } catch (error) {
        return -1;
    }
});
#endif

entry_status_t entry_rumble(float low, float high, uint32_t duration_ms, float scale)
{
    if (!isfinite(low) || !isfinite(high) || !isfinite(scale))
        return ENTRY_ERR_ARG;
    if (!entry_pad || !SDL_GamepadConnected(entry_pad))
        return ENTRY_ERR_NO_PAD;
    float strength = duration_ms == 0 ? 0.0f : vec_clampf(scale, 0.0f, 1.0f);
    float strong = vec_clampf(low, 0.0f, 1.0f) * strength;
    float weak = vec_clampf(high, 0.0f, 1.0f) * strength;
#ifdef __EMSCRIPTEN__
    int32_t result = entry_web_rumble(strong, weak, duration_ms);
    if (result == 0)
        return ENTRY_ERR_UNSUPPORTED;
    return result > 0 ? ENTRY_OK : ENTRY_ERR_RUMBLE;
#else
    SDL_PropertiesID properties = SDL_GetGamepadProperties(entry_pad);
    if (!SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false))
        return ENTRY_ERR_UNSUPPORTED;
    bool submitted = SDL_RumbleGamepad(entry_pad, (Uint16)(strong * (float)UINT16_MAX),
                                       (Uint16)(weak * (float)UINT16_MAX), duration_ms);
    return submitted ? ENTRY_OK : ENTRY_ERR_RUMBLE;
#endif
}

static bool entry_is_selected(SDL_JoystickID id)
{
    return entry_pad != NULL && SDL_GetGamepadID(entry_pad) == id;
}

static void entry_axis(input_t *in, int axis, Sint16 value)
{
    if (axis < 0 || axis >= (int)INPUT_PAD_AXES)
        return;
    float range = value < 0 ? ENTRY_AXIS_NEGATIVE : ENTRY_AXIS_POSITIVE;
    input_feed_pad_axis(in, (input_source_t)(INPUT_SOURCE_PAD_LEFT_X + axis), value / range);
}

static void entry_sample_axes(input_t *in)
{
    if (entry_pad == NULL || in == NULL || in->suspended)
        return;
    for (int i = 0; i < (int)INPUT_PAD_AXES; i++)
        entry_axis(in, i, SDL_GetGamepadAxis(entry_pad, (SDL_GamepadAxis)i));
}

static void entry_open_pad(input_t *in, SDL_JoystickID id, bool added)
{
    if (entry_pad != NULL || !entry_pad_started)
        return;
    assert(id != 0);
    entry_pad = SDL_OpenGamepad(id);
    if (entry_pad == NULL)
        return;
    input_clear_pad(in);
    entry_sample_axes(in);
    if (!added)
        return;
    for (int i = 0; i <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT; i++) {
        input_feed_pad_button(in, (input_key_t)(INPUT_PAD_SOUTH + i),
                              SDL_GetGamepadButton(entry_pad, (SDL_GamepadButton)i));
    }
}

static void entry_next_pad(input_t *in, SDL_JoystickID removed)
{
    assert(entry_pad == NULL && removed != 0);
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (ids == NULL)
        return;
    for (int i = 0; i < count && entry_pad == NULL; i++) {
        if (ids[i] != removed)
            entry_open_pad(in, ids[i], false);
    }
    SDL_free(ids);
}

static SDL_AppResult entry_result(game_status_t status)
{
    switch (status) {
    case GAME_OK:
        return SDL_APP_CONTINUE;
    case GAME_DONE:
        return SDL_APP_SUCCESS;
    default:
        return SDL_APP_FAILURE;
    }
}

static void entry_feed(input_t *in, const SDL_Event *event)
{
    switch (event->type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        entry_unfocused = event->type == SDL_EVENT_WINDOW_FOCUS_LOST;
        input_set_suspended(in, entry_unfocused || entry_hidden);
        break;
    case SDL_EVENT_WINDOW_HIDDEN:
    case SDL_EVENT_WINDOW_SHOWN:
        entry_hidden = event->type == SDL_EVENT_WINDOW_HIDDEN;
        input_set_suspended(in, entry_unfocused || entry_hidden);
        break;
    case SDL_EVENT_QUIT:
        input_feed_quit(in);
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        entry_feed_key(in, &event->key);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        input_feed_button(in, (size_t)event->button.button, event->button.down);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        input_feed_motion(in, (input_motion_t){
            .x = event->motion.x, .y = event->motion.y,
            .delta_x = event->motion.xrel, .delta_y = event->motion.yrel
        });
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        input_feed_scroll(in, event->wheel.y);
        break;
    default:
        entry_feed_pad(in, event);
        break;
    }
}

static void entry_feed_pad(input_t *in, const SDL_Event *event)
{
    assert(event != NULL);
    switch (event->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        entry_open_pad(in, event->gdevice.which, true);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (entry_is_selected(event->gdevice.which)) {
            input_clear_pad(in);
            SDL_CloseGamepad(entry_pad);
            entry_pad = NULL;
            entry_next_pad(in, event->gdevice.which);
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (entry_is_selected(event->gaxis.which))
            entry_axis(in, event->gaxis.axis, event->gaxis.value);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (entry_is_selected(event->gbutton.which)) {
            input_key_t key = (input_key_t)(INPUT_PAD_SOUTH + event->gbutton.button);
            input_feed_pad_button(in, key, event->gbutton.down);
        }
        break;
    default:
        break;
    }
}

static void entry_feed_key(input_t *in, const SDL_KeyboardEvent *key)
{
    if (key->repeat)
        return;
    input_feed_key(in, (size_t)key->scancode, key->down);
}
