/* test_input.c: game-supplied bindings, one-frame edges, and scripted input. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/input.h"
#include "test.h"

enum {
    INPUT_TEST_MOVE = 0,
    INPUT_TEST_LOOK = 1,
    INPUT_TEST_FIRE = 2,
    INPUT_TEST_AXES = 3,
    INPUT_TEST_EDGES = 1
};

static const float INPUT_TEST_MOUSE_PX = 12.0f;
static const float INPUT_TEST_SCRIPT = 0.5f;

static const input_axis_bind_t INPUT_TEST_AXIS_BINDS[INPUT_TEST_AXES] = {
    { INPUT_TEST_MOVE, INPUT_SOURCE_KEYS, INPUT_KEY_W, INPUT_KEY_S },
    { INPUT_TEST_MOVE, INPUT_SOURCE_KEYS, INPUT_KEY_UP, INPUT_KEY_DOWN },
    { INPUT_TEST_LOOK, INPUT_SOURCE_MOUSE_X, INPUT_KEY_NONE, INPUT_KEY_NONE }
};

static const input_edge_bind_t INPUT_TEST_EDGE_BINDS[INPUT_TEST_EDGES] = {
    { INPUT_TEST_FIRE, INPUT_KEY_SPACE }
};

/* Exercises both stick components, thresholds, mixing and device removal. */
static void test_input_pad(void);

/* Check the response at the dead zone, diagonal and outer edge. */
static void test_input_pad_axes(input_t *in);

/* Check that a nonphysical pad sample leaves a copy of the active input unchanged. */
static void test_input_pad_ignored(const input_t *in, input_source_t source, const char *name);

/* Check device changes with a pending press. */
static void test_input_pad_buttons(input_t *in);

/* Fractional response must preserve a small diagonal beyond the inner edge. */
static void test_input_pad_curve(void);

/* The bindings above as a map. */
static input_map_t test_input_map(void);

/* Held keys drive an axis; two binds for one action clamp to 1. */
static void test_input_axes(void);

/* An edge fires on press and clears at end of frame while still held. */
static void test_input_edges(void);

/* Mouse motion accumulates within a frame and clears after it. */
static void test_input_mouse(void);

/* A hidden tab forgets physical controls but keeps scripted replay and quit. */
static void test_input_interrupt(void);

/* The script replaces devices while enabled. */
static void test_input_script(void);

/* Maps naming unknown actions, sources or keys are rejected. */
static void test_input_errors(void);

/* Check the portable spelling of saved letter bindings. */
static void test_input_letters(void);

void test_input_run(void)
{
    test_input_letters();
    test_input_pad();
    test_input_pad_curve();
    test_input_axes();
    test_input_edges();
    test_input_mouse();
    test_input_interrupt();
    test_input_script();
    test_input_errors();
}

static void test_input_letters(void)
{
    char text[INPUT_LETTER_BYTES] = {'?', '?'};
    for (input_key_t key = INPUT_KEY_A; key <= INPUT_KEY_Z; ++key) {
        test_check(input_encode_letter(text, key), "encode letter");
        test_check(text[0] == (char)('A' + key - INPUT_KEY_A) && !text[1], "uppercase spelling");
        test_check(input_is_letter(text) && input_decode_letter(text) == key, "letter round trip");
    }
    test_check(!input_encode_letter(NULL, INPUT_KEY_A), "missing destination");
    test_check(!input_encode_letter(text, INPUT_KEY_NONE) &&
               !input_encode_letter(text, INPUT_KEY_1) &&
               !input_encode_letter(text, INPUT_PAD_START), "non-letter bindings");
    test_check(!input_is_letter(NULL) && !input_is_letter("") && !input_is_letter("AA") &&
               !input_is_letter("a") && !input_is_letter("@") && !input_is_letter("["),
               "invalid letter text");
}

static input_map_t test_input_map(void)
{
    return (input_map_t){
        .axes = INPUT_TEST_AXIS_BINDS,
        .axis_count = (size_t)INPUT_TEST_AXES,
        .edges = INPUT_TEST_EDGE_BINDS,
        .edge_count = (size_t)INPUT_TEST_EDGES
    };
}

static void test_input_axes(void)
{
    input_t in;

    if (!test_check(input_init(&in, test_input_map()) == INPUT_OK, "input init"))
        return;
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), 0.0f), "idle axis is zero");
    input_feed_key(&in, INPUT_KEY_W, true);
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), 1.0f), "held key drives axis");
    input_feed_key(&in, INPUT_KEY_UP, true);
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), 1.0f), "two binds clamp to one");
    input_feed_key(&in, INPUT_KEY_W, false);
    input_feed_key(&in, INPUT_KEY_UP, false);
    input_feed_key(&in, INPUT_KEY_S, true);
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), -1.0f), "negative key");
    input_end_frame(&in);
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), -1.0f), "held key survives the frame");
}

static void test_input_edges(void)
{
    input_t in;

    if (!test_check(input_init(&in, test_input_map()) == INPUT_OK, "input init"))
        return;
    test_check(!input_is_pressed(&in, INPUT_TEST_FIRE), "no edge at rest");
    input_feed_key(&in, INPUT_KEY_SPACE, true);
    test_check(input_is_pressed(&in, INPUT_TEST_FIRE), "edge on press");
    input_end_frame(&in);
    test_check(!input_is_pressed(&in, INPUT_TEST_FIRE), "edge lasts one frame while held");
    input_feed_quit(&in);
    test_check(input_has_quit(&in), "quit is recorded");
    input_feed_key(&in, (size_t)INPUT_KEY_COUNT, true);
    test_check(!input_is_pressed(&in, INPUT_TEST_FIRE), "unknown key is ignored");
}

static void test_input_mouse(void)
{
    input_t in;
    input_motion_t motion = { .delta_x = INPUT_TEST_MOUSE_PX };

    if (!test_check(input_init(&in, test_input_map()) == INPUT_OK, "input init"))
        return;
    input_feed_motion(&in, motion);
    input_feed_motion(&in, motion);
    float moved_px = INPUT_TEST_MOUSE_PX + INPUT_TEST_MOUSE_PX;
    test_check(test_near(input_axis(&in, INPUT_TEST_LOOK), moved_px), "mouse motion accumulates");
    input_end_frame(&in);
    test_check(test_near(input_axis(&in, INPUT_TEST_LOOK), 0.0f), "mouse delta clears");
}

static void test_input_interrupt(void)
{
    input_t in;
    if (!test_check(input_init(&in, test_input_map()) == INPUT_OK, "interrupt bindings"))
        return;
    input_feed_key(&in, INPUT_KEY_W, true);
    input_feed_key(&in, INPUT_KEY_SPACE, true);
    input_feed_pad_axis(&in, INPUT_SOURCE_PAD_LEFT_X, 1);
    input_feed_pad_button(&in, INPUT_PAD_SOUTH, true);
    input_feed_motion(&in, (input_motion_t){.x = 33, .delta_x = 5});
    input_feed_button(&in, 1, true);
    input_feed_scroll(&in, 1);
    input_script_axis(&in, INPUT_TEST_MOVE, INPUT_TEST_SCRIPT);
    input_feed_quit(&in);
    input_set_suspended(&in, true);
    input_feed_key(&in, INPUT_KEY_SPACE, true);
    input_feed_pad_button(&in, INPUT_PAD_SOUTH, true);
    input_feed_pad_axis(&in, INPUT_SOURCE_PAD_LEFT_X, 1);
    input_feed_button(&in, 1, true);
    input_feed_motion(&in, (input_motion_t){.delta_x = 11});
    input_feed_scroll(&in, -1);
    test_check(in.suspended && in.interrupted && in.quit &&
               !input_is_pressed(&in, INPUT_TEST_FIRE) && !in.held[INPUT_KEY_W] &&
               !in.held[INPUT_PAD_SOUTH] && !in.pressed[INPUT_PAD_SOUTH] && in.pad[0] == 0 &&
               !in.mouse_held[0] && !in.mouse_pressed[0] && in.cursor_x == 33 &&
               in.delta_x == 0 && in.scroll_y == 0, "lost physical input is neutral");
    input_end_frame(&in);
    input_set_suspended(&in, true);
    test_check(!in.interrupted && in.suspended, "a second pause does not interrupt again");
    input_set_suspended(&in, false);
    input_feed_key(&in, INPUT_KEY_W, true);
    test_check(in.interrupted && input_axis(&in, INPUT_TEST_MOVE) == 1, "fresh input on return");
    input_end_frame(&in);
    input_set_suspended(&in, false);
    test_check(!in.interrupted && input_axis(&in, INPUT_TEST_MOVE) == 1,
               "duplicate resume preserves held keys");
    input_script_enable(&in, true);
    test_check(!in.interrupted && input_axis(&in, INPUT_TEST_MOVE) == INPUT_TEST_SCRIPT,
               "interruption flag expires and replay survives");
}

static void test_input_script(void)
{
    input_t in;

    if (!test_check(input_init(&in, test_input_map()) == INPUT_OK, "input init"))
        return;
    input_feed_key(&in, INPUT_KEY_W, true);
    input_script_enable(&in, true);
    input_script_axis(&in, INPUT_TEST_MOVE, INPUT_TEST_SCRIPT);
    input_script_press(&in, INPUT_TEST_FIRE, true);
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), INPUT_TEST_SCRIPT),
               "script overrides keys");
    test_check(input_is_pressed(&in, INPUT_TEST_FIRE), "scripted edge");
    input_script_enable(&in, false);
    test_check(test_near(input_axis(&in, INPUT_TEST_MOVE), 1.0f), "devices return");
}

static void test_input_pad(void)
{
    static const input_axis_bind_t axes[] = {
        { 0, INPUT_SOURCE_KEYS, INPUT_KEY_W, INPUT_KEY_S },
        { 0, INPUT_SOURCE_PAD_LEFT_X, INPUT_KEY_NONE, INPUT_KEY_NONE },
        { 1, INPUT_SOURCE_PAD_LEFT_Y, INPUT_KEY_NONE, INPUT_KEY_NONE },
        { 2, INPUT_SOURCE_PAD_RIGHT_TRIGGER, INPUT_KEY_NONE, INPUT_KEY_NONE },
        { 3, INPUT_SOURCE_KEYS, INPUT_PAD_SOUTH, INPUT_PAD_WEST },
        { 4, INPUT_SOURCE_PAD_FORWARD, INPUT_KEY_NONE, INPUT_KEY_NONE }
    };
    static const input_edge_bind_t edge = { 3, INPUT_PAD_SOUTH };
    input_map_t map = {
        .axes = axes, .axis_count = sizeof(axes) / sizeof(axes[0]),
        .edges = &edge, .edge_count = 1,
        .left_stick = { .inner = 0.2f, .outer = 1.0f, .exponent = 2.0f },
        .triggers = { .inner = 0.1f, .outer = 0.9f }
    };
    input_t in;
    if (!test_check(input_init(&in, map) == INPUT_OK, "pad bindings"))
        return;
    test_input_pad_axes(&in);
    test_input_pad_ignored(&in, INPUT_SOURCE_PAD_FORWARD, "pad ignores direct forward samples");
    test_input_pad_ignored(&in, INPUT_SOURCE_KEYS, "pad ignores keys");
    test_input_pad_ignored(&in, INPUT_SOURCE_MOUSE_X, "pad ignores mouse X");
    test_input_pad_ignored(&in, INPUT_SOURCE_MOUSE_Y, "pad ignores mouse Y");
    test_input_pad_buttons(&in);
    map.left_stick.inner = map.left_stick.outer;
    test_check(input_init(&in, map) == INPUT_ERR_MAP, "collapsed range");
    map.left_stick = (input_curve_t){ .exponent = INFINITY };
    test_check(input_init(&in, map) == INPUT_ERR_MAP, "infinite exponent");
}

static void test_input_pad_axes(input_t *in)
{
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_X, 0.1f);
    test_check(input_axis(in, 0) == 0.0f, "inside dead zone");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_X, 0.201f);
    test_check(input_axis(in, 0) > 0.0f && input_axis(in, 0) < 0.00001f, "continuous edge");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_X, 0.6f);
    test_check(fabsf(input_axis(in, 0) - 0.25f) < 0.000001f, "half travel squared");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_X, 1.0f);
    test_check(input_axis(in, 0) == 1.0f, "full deflection");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_X, 0.8f);
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_Y, 0.8f);
    float x = input_axis(in, 0);
    float y = input_axis(in, 1);
    test_check(x == y && fabsf(x * x + y * y - 1.0f) < 0.000001f, "unit diagonal");
    test_check(input_axis(in, 4) == -y, "up is positive forward");
    input_feed_key(in, INPUT_KEY_W, true);
    test_check(input_axis(in, 0) == 1.0f, "keyboard plus stick clamps");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_RIGHT_TRIGGER, 0.1f);
    test_check(input_axis(in, 2) == 0.0f, "trigger inner edge");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_RIGHT_TRIGGER, 0.5f);
    test_check(test_near(input_axis(in, 2), 0.5f), "trigger rescale");
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_RIGHT_TRIGGER, 0.9f);
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_RIGHT_TRIGGER, NAN);
    test_check(input_axis(in, 2) == 1.0f, "trigger outer edge and ignored NaN");
}

static void test_input_pad_ignored(const input_t *in, input_source_t source, const char *name)
{
    assert(in != NULL && name != NULL);
    input_t copy = {0};
    memcpy(&copy, in, sizeof(copy));
    input_feed_pad_axis(&copy, source, 1.0f);
    test_check(memcmp(&copy, in, sizeof(copy)) == 0, name);
}

static void test_input_pad_buttons(input_t *in)
{
    input_feed_pad_button(in, INPUT_PAD_SOUTH, true);
    test_check(input_is_pressed(in, 3) && input_axis(in, 3) == 1.0f, "pad button press");
    input_script_enable(in, true);
    test_check(input_axis(in, 0) == 0.0f && !input_is_pressed(in, 3), "script wins");
    input_script_enable(in, false);
    input_end_frame(in);
    input_feed_pad_button(in, INPUT_PAD_SOUTH, true);
    test_check(!input_is_pressed(in, 3) && input_axis(in, 3) == 1.0f, "no repeat edge");
    input_clear_pad(in);
    test_check(input_axis(in, 0) == 1.0f && input_axis(in, 1) == 0.0f &&
               input_axis(in, 2) == 0.0f && input_axis(in, 3) == 0.0f, "detach keeps key");
    input_feed_key(in, INPUT_KEY_W, false);
    input_feed_pad_axis(in, INPUT_SOURCE_PAD_LEFT_Y, 0.1f);
    test_check(input_axis(in, 0) == 0.0f && input_axis(in, 1) == 0.0f, "no raw carry");
    /* The old pad can disconnect before its press reaches game_frame. A replacement
     * can then produce a fresh edge on that same button within the same frame. */
    input_feed_pad_button(in, INPUT_PAD_SOUTH, true);
    input_feed_pad_button(in, INPUT_PAD_DOWN, true);
    input_clear_pad(in);
    test_check(!input_is_pressed(in, 3) && !in->held[INPUT_PAD_DOWN] &&
               !in->pressed[INPUT_PAD_DOWN], "handoff drops pending accept and direction");
    input_feed_pad_button(in, INPUT_PAD_SOUTH, true);
    test_check(input_is_pressed(in, 3) && input_axis(in, 3) == 1, "fresh replacement press");
}

static void test_input_pad_curve(void)
{
    static const input_axis_bind_t axes[] = {
        { 0, INPUT_SOURCE_PAD_LEFT_X, INPUT_KEY_NONE, INPUT_KEY_NONE },
        { 1, INPUT_SOURCE_PAD_LEFT_Y, INPUT_KEY_NONE, INPUT_KEY_NONE }
    };
    input_map_t map = {
        .axes = axes, .axis_count = sizeof(axes) / sizeof(axes[0]),
        .left_stick = { .inner = 0.25f, .exponent = 0.25f }
    };
    input_t in;
    if (!test_check(input_init(&in, map) == INPUT_OK, "fractional stick curve"))
        return;
    /* Signed counts (-8192, -2). The radius rounds to 0.25 as a float, yet
     * the fourth root of the rescaled travel is nearly one percent. */
    input_feed_pad_axis(&in, INPUT_SOURCE_PAD_LEFT_X, -0.25f);
    test_check(input_axis(&in, 0) == 0, "on the exact inner edge");
    input_feed_pad_axis(&in, INPUT_SOURCE_PAD_LEFT_Y, -2.0f / 32768.0f);
    test_check(fabsf(input_axis(&in, 0) + 0.009983486f) < 1e-7f &&
               fabsf(input_axis(&in, 1) + 0.000002437374f) < 1e-9f,
               "radial response beyond the inner edge");
    input_feed_pad_axis(&in, INPUT_SOURCE_PAD_LEFT_Y, 0);
    test_check(input_axis(&in, 0) == 0 && input_axis(&in, 1) == 0, "back on the edge");
}

static void test_input_errors(void)
{
    input_t in;
    input_axis_bind_t bad_axis = { INPUT_MAX_ACTIONS, INPUT_SOURCE_KEYS, INPUT_KEY_W, INPUT_KEY_S };
    input_edge_bind_t bad_edge = { INPUT_TEST_FIRE, INPUT_KEY_NONE };
    input_map_t map = { .axes = &bad_axis, .axis_count = 1 };

    test_check(input_init(NULL, test_input_map()) == INPUT_ERR_ARG, "init null");
    test_check(input_init(&in, map) == INPUT_ERR_MAP, "unknown action rejected");
    bad_axis = (input_axis_bind_t){
        .action = INPUT_TEST_MOVE,
        .source = (input_source_t)(INPUT_SOURCE_PAD_FORWARD + 1)
    };
    test_check(input_init(&in, map) == INPUT_ERR_MAP, "unknown axis source rejected");
    map = (input_map_t){ .edges = &bad_edge, .edge_count = 1 };
    test_check(input_init(&in, map) == INPUT_ERR_MAP, "edge without a key rejected");
    map = (input_map_t){ .axes = NULL, .axis_count = 1 };
    test_check(input_init(&in, map) == INPUT_ERR_ARG, "missing table rejected");
    test_check(test_near(input_axis(NULL, INPUT_TEST_MOVE), 0.0f), "axis null");
    test_check(input_look_delta(NULL, INPUT_TEST_MOVE, 1, 1) == 0, "look null");
    test_check(input_init(&in, test_input_map()) == INPUT_OK, "initialize scripted input");
    input_script_enable(&in, true);
    /* A missing upper bound can read the adjacent press flags as a zero axis. */
    for (size_t action = 0; action < (size_t)INPUT_MAX_ACTIONS; action++) {
        input_script_press(&in, action, true);
    }
    test_check(input_axis(&in, INPUT_MAX_ACTIONS) == 0, "scripted axis past end");
    test_check(input_look_delta(&in, INPUT_MAX_ACTIONS, 1, 1) == 0, "scripted look past end");
    test_check(!input_is_pressed(&in, INPUT_MAX_ACTIONS), "pressed unknown action");
}
