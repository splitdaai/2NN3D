/* input.c: owns keyboard, mouse, gamepad and action state fed by the platform layer. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/input.h"
#include "nn3d/vec.h"

enum { INPUT_MAX_BINDS = 64 };

typedef struct {
    float keys;
    float mouse;
    float pad;
} input_sample_t;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define INPUT_TRY(expr)                       \
    do {                                      \
        input_status_t input_try_s_ = (expr); \
        if (input_try_s_ != INPUT_OK)         \
            return input_try_s_;              \
    } while (0)

/* Rejects a NULL input or a NULL array with a non-zero count.
 * Fails with INPUT_ERR_ARG. */
static input_status_t input_validate_args(const input_t *in, input_map_t map);

/* Rejects a map with too many binds or a bind out of range.
 * Fails with INPUT_ERR_MAP. */
static input_status_t input_validate_map(input_map_t map);

/* True when every axis bind names a known action and usable keys. */
static bool input_axes_are_valid(input_map_t map);

/* True when every edge bind names a known action and a real key. */
static bool input_edges_are_valid(input_map_t map);

/* True when key indexes the held and pressed arrays. */
static bool input_is_key(size_t key);

/* Resolve omitted thresholds on a private copy. */
static input_curve_t input_defaults(input_curve_t curve);

/* True for a finite, increasing response interval with positive exponent. */
static bool input_is_valid_curve(input_curve_t curve);

/* Maps a nonnegative magnitude to [0, 1]. */
static float input_response(input_curve_t curve, double magnitude);

/* Updates both components using a shared radius, retaining the last raw partner. */
static void input_stick(input_t *in, size_t first, input_curve_t curve);

/* Samples the action once, preserving units until the caller chooses its scale. */
static input_sample_t input_sample(const input_t *in, size_t action);

/* Accumulate one validated binding into the matching unit, borrowing all arguments. */
static void input_add_bind(const input_t *in, input_sample_t *sample,
                           const input_axis_bind_t *bind);

/* +1, -1, or 0 from the two keys of a key bind. */
static float input_key_pair(const input_t *in, input_key_t positive, input_key_t negative);

input_key_t input_decode_letter(const char *text)
{
    if (!text || text[0] < 'A' || text[0] > 'Z' || text[1])
        return INPUT_KEY_NONE;
    return (input_key_t)(INPUT_KEY_A + text[0] - 'A');
}

bool input_encode_letter(char text[INPUT_LETTER_BYTES], input_key_t key)
{
    if (!text || key < INPUT_KEY_A || key > INPUT_KEY_Z)
        return false;
    text[0] = (char)('A' + key - INPUT_KEY_A);
    text[1] = 0;
    return true;
}

bool input_is_letter(const char *text)
{
    return input_decode_letter(text) != INPUT_KEY_NONE;
}

input_status_t input_init(input_t *in, input_map_t map)
{
    INPUT_TRY(input_validate_args(in, map));
    map.left_stick = input_defaults(map.left_stick);
    map.right_stick = input_defaults(map.right_stick);
    map.triggers = input_defaults(map.triggers);
    INPUT_TRY(input_validate_map(map));

    memset(in, 0, sizeof(*in));
    in->map = map;
    return INPUT_OK;
}

void input_interrupt(input_t *in)
{
    if (!in)
        return;
    memset(in->held, 0, sizeof(in->held));
    memset(in->mouse_held, 0, sizeof(in->mouse_held));
    input_clear_pad(in);
    input_end_frame(in);
    in->interrupted = true;
}

void input_set_suspended(input_t *in, bool suspended)
{
    if (!in || in->suspended == suspended)
        return;
    input_interrupt(in);
    in->suspended = suspended;
}

void input_feed_key(input_t *in, size_t key, bool down)
{
    if (!in || in->suspended || key >= (size_t)INPUT_KEY_COUNT)
        return;
    in->held[key] = down;
    if (down)
        in->pressed[key] = true;
}

void input_feed_pad_button(input_t *in, input_key_t button, bool down)
{
    if (!in || in->suspended || button < INPUT_PAD_SOUTH || button >= INPUT_DIGITAL_COUNT)
        return;
    if (down && !in->held[button])
        in->pressed[button] = true;
    in->held[button] = down;
}

void input_clear_pad(input_t *in)
{
    if (in == NULL)
        return;
    memset(in->pad, 0, sizeof(in->pad));
    memset(in->pad_raw, 0, sizeof(in->pad_raw));
    for (size_t i = INPUT_PAD_SOUTH; i < INPUT_DIGITAL_COUNT; i++) {
        in->held[i] = false;
        in->pressed[i] = false;
    }
}

void input_feed_pad_axis(input_t *in, input_source_t axis, float value)
{
    if (!in || in->suspended || axis < INPUT_SOURCE_PAD_LEFT_X ||
        axis >= INPUT_SOURCE_PAD_FORWARD || !isfinite(value))
        return;
    size_t i = (size_t)axis - INPUT_SOURCE_PAD_LEFT_X;
    float sample = vec_clampf(value, -1.0f, 1.0f);
    if (in->pad_raw[i] == sample)
        return;
    in->pad_raw[i] = sample;
    if (axis <= INPUT_SOURCE_PAD_LEFT_Y)
        input_stick(in, 0, in->map.left_stick);
    else if (axis <= INPUT_SOURCE_PAD_RIGHT_Y)
        input_stick(in, INPUT_SOURCE_PAD_RIGHT_X - INPUT_SOURCE_PAD_LEFT_X, in->map.right_stick);
    else
        in->pad[i] = input_response(in->map.triggers, in->pad_raw[i]);
}

void input_feed_button(input_t *in, size_t button, bool down)
{
    if (!in || in->suspended || button < 1 || button > (size_t)INPUT_MOUSE_BUTTONS)
        return;

    size_t idx = button - 1;
    in->mouse_held[idx] = down;
    if (down)
        in->mouse_pressed[idx] = true;
}

void input_feed_motion(input_t *in, input_motion_t motion)
{
    if (!in || in->suspended)
        return;
    in->cursor_x = motion.x;
    in->cursor_y = motion.y;
    in->delta_x += motion.delta_x;
    in->delta_y += motion.delta_y;
}

void input_feed_scroll(input_t *in, float delta_y)
{
    if (!in || in->suspended)
        return;
    in->scroll_y += delta_y;
}

void input_feed_quit(input_t *in)
{
    if (in == NULL)
        return;
    in->quit = true;
}

void input_end_frame(input_t *in)
{
    if (in == NULL)
        return;
    in->interrupted = false;
    memset(in->pressed, 0, sizeof(in->pressed));
    memset(in->mouse_pressed, 0, sizeof(in->mouse_pressed));
    in->delta_x = 0.0f;
    in->delta_y = 0.0f;
    in->scroll_y = 0.0f;
}

float input_axis(const input_t *in, size_t action)
{
    if (in == NULL || action >= (size_t)INPUT_MAX_ACTIONS)
        return 0;
    if (in->scripted)
        return in->script_axis[action]; /* Preserve signed zero through replay. */
    input_sample_t s = input_sample(in, action);
    return vec_clampf(s.keys + s.pad, -1.0f, 1.0f) + s.mouse;
}

float input_look_delta(const input_t *in, size_t action, float per_pixel, float per_pad)
{
    if (in == NULL || action >= (size_t)INPUT_MAX_ACTIONS)
        return 0;
    if (in->scripted)
        return in->script_axis[action] * per_pixel;
    input_sample_t s = input_sample(in, action);
    float pixels = vec_clampf(s.keys, -1.0f, 1.0f) + s.mouse;
    return pixels * per_pixel + vec_clampf(s.pad, -1.0f, 1.0f) * per_pad;
}

bool input_is_pressed(const input_t *in, size_t action)
{
    if (in == NULL || action >= (size_t)INPUT_MAX_ACTIONS)
        return false;
    if (in->scripted)
        return in->script_pressed[action];

    assert(in->map.edge_count <= (size_t)INPUT_MAX_BINDS);
    for (size_t idx = 0; idx < in->map.edge_count; idx++) {
        const input_edge_bind_t *bind = &in->map.edges[idx];

        if (bind->action == action && in->pressed[bind->key])
            return true;
    }
    return false;
}

bool input_has_quit(const input_t *in)
{
    if (in == NULL)
        return false;
    return in->quit;
}

void input_script_enable(input_t *in, bool enabled)
{
    if (in == NULL)
        return;
    in->scripted = enabled;
}

void input_script_axis(input_t *in, size_t action, float value)
{
    if (in == NULL || action >= (size_t)INPUT_MAX_ACTIONS)
        return;
    in->script_axis[action] = value;
}

void input_script_press(input_t *in, size_t action, bool pressed)
{
    if (in == NULL || action >= (size_t)INPUT_MAX_ACTIONS)
        return;
    in->script_pressed[action] = pressed;
}

static input_status_t input_validate_args(const input_t *in, input_map_t map)
{
    bool axes_missing = map.axes == NULL && map.axis_count != 0;
    bool edges_missing = map.edges == NULL && map.edge_count != 0;

    if (in == NULL || axes_missing || edges_missing)
        return INPUT_ERR_ARG;
    return INPUT_OK;
}

static input_status_t input_validate_map(input_map_t map)
{
    bool fits = map.axis_count <= (size_t)INPUT_MAX_BINDS
             && map.edge_count <= (size_t)INPUT_MAX_BINDS;

    if (!input_is_valid_curve(map.left_stick) || !input_is_valid_curve(map.right_stick) ||
        !input_is_valid_curve(map.triggers))
        return INPUT_ERR_MAP;
    if (!fits || !input_axes_are_valid(map) || !input_edges_are_valid(map))
        return INPUT_ERR_MAP;
    return INPUT_OK;
}

static bool input_axes_are_valid(input_map_t map)
{
    assert(map.axis_count <= (size_t)INPUT_MAX_BINDS);
    for (size_t idx = 0; idx < map.axis_count; idx++) {
        const input_axis_bind_t *bind = &map.axes[idx];

        if (bind->action >= (size_t)INPUT_MAX_ACTIONS)
            return false;
        if ((size_t)bind->source > INPUT_SOURCE_PAD_FORWARD)
            return false;
        if (!input_is_key((size_t)bind->positive) || !input_is_key((size_t)bind->negative))
            return false;
    }
    return true;
}

static bool input_edges_are_valid(input_map_t map)
{
    assert(map.edge_count <= (size_t)INPUT_MAX_BINDS);
    for (size_t idx = 0; idx < map.edge_count; idx++) {
        const input_edge_bind_t *bind = &map.edges[idx];

        if (bind->action >= (size_t)INPUT_MAX_ACTIONS)
            return false;
        if (bind->key == INPUT_KEY_NONE || !input_is_key((size_t)bind->key))
            return false;
    }
    return true;
}

static bool input_is_key(size_t key)
{
    return key < (size_t)INPUT_DIGITAL_COUNT;
}

static input_curve_t input_defaults(input_curve_t curve)
{
    if (curve.outer == 0.0f)
        curve.outer = 1.0f;
    if (curve.exponent == 0.0f)
        curve.exponent = 1.0f;
    return curve;
}

static bool input_is_valid_curve(input_curve_t curve)
{
    return curve.inner >= 0.0f && curve.inner < curve.outer && curve.outer <= 1.0f &&
           curve.exponent > 0.0f && isfinite(curve.exponent);
}

static float input_response(input_curve_t curve, double magnitude)
{
    if (magnitude <= curve.inner)
        return 0.0f;
    if (magnitude >= curve.outer)
        return 1.0f;
    float t = (float)((magnitude - curve.inner) / ((double)curve.outer - curve.inner));
    return curve.exponent == 1.0f ? t : powf(t, curve.exponent);
}

static void input_stick(input_t *in, size_t first, input_curve_t curve)
{
    assert(in != NULL && first + 1 < INPUT_PAD_AXES);
    assert(input_is_valid_curve(curve));
    float x = in->pad_raw[first];
    float y = in->pad_raw[first + 1];
    /* The axes are bounded. Keep the radius in double until the inner edge
     * is subtracted. Rounding first can erase travel that a low exponent amplifies. */
    double radius = sqrt((double)x * x + (double)y * y);
    double scale = radius > 0 ? input_response(curve, radius) / radius : 0;
    in->pad[first] = (float)(x * scale);
    in->pad[first + 1] = (float)(y * scale);
}

static input_sample_t input_sample(const input_t *in, size_t action)
{
    assert(in && !in->scripted && action < (size_t)INPUT_MAX_ACTIONS);
    assert(in->map.axis_count <= (size_t)INPUT_MAX_BINDS);
    input_sample_t s = {0};
    for (size_t idx = 0; idx < in->map.axis_count; idx++) {
        const input_axis_bind_t *bind = &in->map.axes[idx];
        if (bind->action == action)
            input_add_bind(in, &s, bind);
    }
    return s;
}

static void input_add_bind(const input_t *in, input_sample_t *sample,
                           const input_axis_bind_t *bind)
{
    assert(in && sample && bind);
    assert((size_t)bind->source <= INPUT_SOURCE_PAD_FORWARD);
    switch (bind->source) {
    case INPUT_SOURCE_KEYS:
        sample->keys += input_key_pair(in, bind->positive, bind->negative);
        break;
    case INPUT_SOURCE_MOUSE_X:
        sample->mouse += in->delta_x;
        break;
    case INPUT_SOURCE_MOUSE_Y:
        sample->mouse += in->delta_y;
        break;
    case INPUT_SOURCE_PAD_FORWARD:
        sample->pad -= in->pad[INPUT_SOURCE_PAD_LEFT_Y - INPUT_SOURCE_PAD_LEFT_X];
        break;
    default:
        sample->pad += in->pad[(size_t)bind->source - INPUT_SOURCE_PAD_LEFT_X];
        break;
    }
}

static float input_key_pair(const input_t *in, input_key_t positive, input_key_t negative)
{
    float value = 0.0f;

    assert(input_is_key((size_t)positive));
    assert(input_is_key((size_t)negative));
    if (positive != INPUT_KEY_NONE && in->held[positive])
        value += 1.0f;
    if (negative != INPUT_KEY_NONE && in->held[negative])
        value -= 1.0f;
    return value;
}
