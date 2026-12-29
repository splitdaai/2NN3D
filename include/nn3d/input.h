#ifndef NN_INPUT_H
#define NN_INPUT_H

#include <stdbool.h>
#include <stddef.h>

enum {
    INPUT_KEY_COUNT = 512,
    INPUT_MOUSE_BUTTONS = 3,
    INPUT_MAX_ACTIONS = 32
};

typedef enum {
    INPUT_OK = 0,
    INPUT_ERR_ARG = -1,
    INPUT_ERR_MAP = -2
} input_status_t;

/* Physical keys. Values are USB HID keyboard usage ids, the numbering the
 * platform layer's scancodes already use, so no translation table exists. */
typedef enum {
    INPUT_KEY_NONE = 0,
    INPUT_KEY_A = 4,
    INPUT_KEY_B = 5,
    INPUT_KEY_C = 6,
    INPUT_KEY_D = 7,
    INPUT_KEY_E = 8,
    INPUT_KEY_F = 9,
    INPUT_KEY_G = 10,
    INPUT_KEY_H = 11,
    INPUT_KEY_I = 12,
    INPUT_KEY_J = 13,
    INPUT_KEY_K = 14,
    INPUT_KEY_L = 15,
    INPUT_KEY_M = 16,
    INPUT_KEY_N = 17,
    INPUT_KEY_O = 18,
    INPUT_KEY_P = 19,
    INPUT_KEY_Q = 20,
    INPUT_KEY_R = 21,
    INPUT_KEY_S = 22,
    INPUT_KEY_T = 23,
    INPUT_KEY_U = 24,
    INPUT_KEY_V = 25,
    INPUT_KEY_W = 26,
    INPUT_KEY_X = 27,
    INPUT_KEY_Y = 28,
    INPUT_KEY_Z = 29,
    INPUT_KEY_1 = 30,
    INPUT_KEY_2 = 31,
    INPUT_KEY_3 = 32,
    INPUT_KEY_4 = 33,
    INPUT_KEY_5 = 34,
    INPUT_KEY_6 = 35,
    INPUT_KEY_7 = 36,
    INPUT_KEY_8 = 37,
    INPUT_KEY_9 = 38,
    INPUT_KEY_0 = 39,
    INPUT_KEY_ENTER = 40,
    INPUT_KEY_ESCAPE = 41,
    INPUT_KEY_BACKSPACE = 42,
    INPUT_KEY_TAB = 43,
    INPUT_KEY_SPACE = 44,
    INPUT_KEY_F1 = 58,
    INPUT_KEY_F2 = 59,
    INPUT_KEY_F3 = 60,
    INPUT_KEY_F4 = 61,
    INPUT_KEY_F5 = 62,
    INPUT_KEY_F6 = 63,
    INPUT_KEY_F7 = 64,
    INPUT_KEY_F8 = 65,
    INPUT_KEY_F9 = 66,
    INPUT_KEY_F10 = 67,
    INPUT_KEY_F11 = 68,
    INPUT_KEY_F12 = 69,
    INPUT_KEY_RIGHT = 79,
    INPUT_KEY_LEFT = 80,
    INPUT_KEY_DOWN = 81,
    INPUT_KEY_UP = 82,
    INPUT_KEY_LCTRL = 224,
    INPUT_KEY_LSHIFT = 225,
    INPUT_KEY_LALT = 226,
    INPUT_KEY_RCTRL = 228,
    INPUT_KEY_RSHIFT = 229,
    INPUT_KEY_RALT = 230,

    /* Pad buttons use the same axis pairs and edge bindings, after all scancodes. */
    INPUT_PAD_SOUTH = INPUT_KEY_COUNT,
    INPUT_PAD_EAST,
    INPUT_PAD_WEST,
    INPUT_PAD_NORTH,
    INPUT_PAD_BACK,
    INPUT_PAD_GUIDE,
    INPUT_PAD_START,
    INPUT_PAD_LEFT_STICK,
    INPUT_PAD_RIGHT_STICK,
    INPUT_PAD_LEFT_SHOULDER,
    INPUT_PAD_RIGHT_SHOULDER,
    INPUT_PAD_UP,
    INPUT_PAD_DOWN,
    INPUT_PAD_LEFT,
    INPUT_PAD_RIGHT,
    INPUT_DIGITAL_COUNT
} input_key_t;

typedef enum {
    INPUT_SOURCE_KEYS = 0,
    INPUT_SOURCE_MOUSE_X = 1,
    INPUT_SOURCE_MOUSE_Y = 2,
    INPUT_SOURCE_PAD_LEFT_X,
    INPUT_SOURCE_PAD_LEFT_Y,
    INPUT_SOURCE_PAD_RIGHT_X,
    INPUT_SOURCE_PAD_RIGHT_Y,
    INPUT_SOURCE_PAD_LEFT_TRIGGER,
    INPUT_SOURCE_PAD_RIGHT_TRIGGER,
    INPUT_SOURCE_PAD_FORWARD /* Negated left Y for a positive forward action. */
} input_source_t;

/* Applied to a stick's radius or a trigger's value. Zero outer or exponent selects 1.
 * Require 0 <= inner < outer <= 1 and a positive effective exponent. */
typedef struct {
    float inner;
    float outer;
    float exponent;
} input_curve_t;

enum { INPUT_PAD_AXES = INPUT_SOURCE_PAD_FORWARD - INPUT_SOURCE_PAD_LEFT_X };

/* One source feeding an action's axis. A key source adds +1 while positive
 * is held and -1 while negative is held; INPUT_KEY_NONE disables a side.
 * A mouse source adds this frame's pixel delta and ignores the keys. */
typedef struct {
    size_t action;
    input_source_t source;
    input_key_t positive;
    input_key_t negative;
} input_axis_bind_t;

/* One key whose fresh press fires an action for one frame. */
typedef struct {
    size_t action;
    input_key_t key;
} input_edge_bind_t;

/* The game's bindings. Both arrays are borrowed and outlive the input.
 * Action ids are the game's own, each below INPUT_MAX_ACTIONS. */
typedef struct {
    const input_axis_bind_t *axes;
    size_t axis_count;
    const input_edge_bind_t *edges;
    size_t edge_count;
    input_curve_t left_stick;
    input_curve_t right_stick;
    input_curve_t triggers;
} input_map_t;

/* Mouse position in window pixels and the motion since the last event. */
typedef struct {
    float x;
    float y;
    float delta_x;
    float delta_y;
} input_motion_t;

/* held and pressed are indexed by input_key_t. pressed, mouse_pressed, the
 * deltas, and scroll_y describe one frame and are cleared by
 * input_end_frame. While scripted is set, axis and edge queries read the
 * script arrays and ignore the devices. */
typedef struct {
    input_map_t map;
    bool held[INPUT_DIGITAL_COUNT];
    bool pressed[INPUT_DIGITAL_COUNT];
    float pad_raw[INPUT_PAD_AXES];
    float pad[INPUT_PAD_AXES];
    bool mouse_held[INPUT_MOUSE_BUTTONS];
    bool mouse_pressed[INPUT_MOUSE_BUTTONS];
    float cursor_x;
    float cursor_y;
    float delta_x;
    float delta_y;
    float scroll_y;
    bool quit;
    bool suspended;   /* A hidden or unfocused window ignores physical input. */
    bool interrupted; /* Also survives a loss and return between frames. */
    bool scripted;
    float script_axis[INPUT_MAX_ACTIONS];
    bool script_pressed[INPUT_MAX_ACTIONS];
} input_t;

enum { INPUT_LETTER_BYTES = sizeof("A") };

/* Decode one uppercase ASCII letter. Return INPUT_KEY_NONE for NULL or invalid text. */
input_key_t input_decode_letter(const char *text);

/* Write a terminated uppercase letter. Return false for NULL or a non-letter key. */
bool input_encode_letter(char text[INPUT_LETTER_BYTES], input_key_t key);

/* True for a single uppercase letter suitable for a settings field. */
bool input_is_letter(const char *text);

/* Clears device state and stores the bindings. Opens no device.
 * Fails with INPUT_ERR_ARG on NULL or a NULL array with a non-zero count.
 * Fails with INPUT_ERR_MAP when a bind names an action or key out of range. */
input_status_t input_init(input_t *in, input_map_t map);

/* Forget physical controls, including pending edges. Keep the cursor, bindings,
 * scripted inputs and quit request. Sets interrupted until input_end_frame. */
void input_interrupt(input_t *in);

/* Interrupt on suspension. On return, flag the first frame for timebase reset.
 * Repeating the current state or passing NULL is harmless. */
void input_set_suspended(input_t *in, bool suspended);

/* Records a key going down or up. The platform filters auto-repeat.
 * A NULL input or a key past INPUT_KEY_COUNT is ignored. */
void input_feed_key(input_t *in, size_t key, bool down);

/* Normalized sticks point right and down in [-1, 1]. Triggers range from 0 to 1.
 * Feed the six physical sources only. Non-finite or unknown samples are ignored. */
void input_feed_pad_axis(input_t *in, input_source_t axis, float value);

/* Accepts INPUT_PAD_SOUTH through INPUT_PAD_RIGHT. Held repeats produce no edge. */
void input_feed_pad_button(input_t *in, input_key_t button, bool down);

/* Drops held buttons, pending edges and both halves of each stick on disconnection. */
void input_clear_pad(input_t *in);

/* Records a mouse button, numbered from 1. Unknown buttons are ignored. */
void input_feed_button(input_t *in, size_t button, bool down);

/* Stores the cursor and accumulates the motion delta. */
void input_feed_motion(input_t *in, input_motion_t motion);

/* Accumulates vertical wheel motion. */
void input_feed_scroll(input_t *in, float delta_y);

/* Records a close request. */
void input_feed_quit(input_t *in);

/* Clears one-frame edges and deltas. Call after the frame has read them,
 * because the platform delivers events before each frame runs. */
void input_end_frame(input_t *in);

/* Summed axis for an action. Keys and pad clamp to [-1, 1]; mouse sources
 * add pixel deltas on top. Returns 0 for NULL or an unknown action. */
float input_axis(const input_t *in, size_t action);

/* Keys, pixels and scripted deltas use per_pixel. Analog pads use the angle for
 * full travel this frame (radians per second times frame seconds). Returns 0 for
 * NULL or an unknown action. */
float input_look_delta(const input_t *in, size_t action, float per_pixel, float per_pad);

/* True on the frame a bound key was freshly pressed. False for NULL or an
 * unknown action. */
bool input_is_pressed(const input_t *in, size_t action);

/* True after a close request. */
bool input_has_quit(const input_t *in);

/* When enabled, axis and edge queries read the script instead of devices. */
void input_script_enable(input_t *in, bool enabled);

/* Sets one scripted axis. Read only while the script is enabled. */
void input_script_axis(input_t *in, size_t action, float value);

/* Sets one scripted edge. It stays set until the caller clears it. */
void input_script_press(input_t *in, size_t action, bool pressed);

#endif /* NN_INPUT_H */
