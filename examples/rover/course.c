/* course.c: reads the rover's bounded, line-oriented course format. */

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demo_actions.h"
#include "course.h"

enum {
    COURSE_LINE_BYTES = 192,
    COURSE_MAX_LINES = 4096,
    COURSE_PROP_FIELDS = 9,
    COURSE_PANEL_FIELDS = 10,
    COURSE_PLAYER_FIELDS = 7,
    COURSE_KEY_AXIS_FIELDS = 5,
    COURSE_SINGLE_AXIS_FIELDS = 3,
    COURSE_EDGE_FIELDS = 3
};

static const float COURSE_AXIS_TOLERANCE = 0.00001f;

typedef struct course_record course_record_t;

typedef struct {
    const course_record_t *record;
    char *items[COURSE_PANEL_FIELDS];
    size_t count;
} course_words_t;

typedef struct {
    const char *name;
    int value;
} course_name_t;

struct course_record {
    const char *name;
    course_status_t (*apply)(course_t *out, const course_words_t *words);
    course_skin_t skin;
    bool push_target;
};

#define COURSE_LOOKUP(out, word, table) \
    course_find_name((out), (word), (table), COURSE_COUNT(table))
#define COURSE_COUNT(array) (sizeof(array) / sizeof((array)[0]))

static const course_name_t COURSE_AXES[] = {
    {"forward", DEMO_ACTION_FORWARD}, {"steer", DEMO_ACTION_STEER},
    {"parking-brake", DEMO_ACTION_PARKING_BRAKE}, {"brake", DEMO_ACTION_BRAKE},
    {"rise", DEMO_ACTION_RISE}, {"look-x", DEMO_ACTION_LOOK_X}, {"look-y", DEMO_ACTION_LOOK_Y}
};
static const course_name_t COURSE_EDGES[] = {
    {"parking-brake", DEMO_ACTION_PARKING_BRAKE},
    {"toggle", DEMO_ACTION_TOGGLE}, {"reset", DEMO_ACTION_RESET},
    {"debug", DEMO_ACTION_DEBUG}, {"quit", DEMO_ACTION_QUIT}, {"gust", DEMO_ACTION_GUST},
    {"grass", DEMO_ACTION_GRASS}, {"daylight", DEMO_ACTION_DAYLIGHT},
    {"shadows", DEMO_ACTION_SHADOWS}, {"impacts", DEMO_ACTION_IMPACTS},
    {"rumble", DEMO_ACTION_RUMBLE}, {"stop-rumble", DEMO_ACTION_STOP_RUMBLE},
    {"sample", DEMO_ACTION_SAMPLE}, {"pause", DEMO_ACTION_PAUSE},
    {"cascades", DEMO_ACTION_CASCADES}, {"output", DEMO_ACTION_OUTPUT},
    {"bloom", DEMO_ACTION_BLOOM}, {"filter", DEMO_ACTION_FILTER},
    {"material", DEMO_ACTION_MATERIAL}, {"lights", DEMO_ACTION_LIGHTS},
    {"queue", DEMO_ACTION_QUEUE}, {"pennant", DEMO_ACTION_PENNANT},
    {"login-advance", DEMO_ACTION_LOGIN_ADVANCE}, {"login-decline", DEMO_ACTION_LOGIN_DECLINE},
    {"login-cancel", DEMO_ACTION_LOGIN_CANCEL}, {"login-expire", DEMO_ACTION_LOGIN_EXPIRE}
};
static const course_name_t COURSE_SOURCES[] = {
    {"keys", INPUT_SOURCE_KEYS}, {"mouse-x", INPUT_SOURCE_MOUSE_X},
    {"mouse-y", INPUT_SOURCE_MOUSE_Y},
    {"pad-left-x", INPUT_SOURCE_PAD_LEFT_X},
    {"pad-left-y", INPUT_SOURCE_PAD_LEFT_Y},
    {"pad-right-x", INPUT_SOURCE_PAD_RIGHT_X},
    {"pad-right-y", INPUT_SOURCE_PAD_RIGHT_Y},
    {"pad-left-trigger", INPUT_SOURCE_PAD_LEFT_TRIGGER},
    {"pad-right-trigger", INPUT_SOURCE_PAD_RIGHT_TRIGGER},
    {"pad-forward", INPUT_SOURCE_PAD_FORWARD}
};
static const course_name_t COURSE_KEYS[] = {
    {"none", INPUT_KEY_NONE},
    {"a", INPUT_KEY_A}, {"b", INPUT_KEY_B},
    {"c", INPUT_KEY_C}, {"d", INPUT_KEY_D},
    {"e", INPUT_KEY_E}, {"f", INPUT_KEY_F},
    {"g", INPUT_KEY_G}, {"h", INPUT_KEY_H},
    {"i", INPUT_KEY_I}, {"j", INPUT_KEY_J},
    {"k", INPUT_KEY_K}, {"l", INPUT_KEY_L},
    {"m", INPUT_KEY_M}, {"n", INPUT_KEY_N},
    {"o", INPUT_KEY_O}, {"p", INPUT_KEY_P},
    {"q", INPUT_KEY_Q}, {"r", INPUT_KEY_R},
    {"s", INPUT_KEY_S}, {"t", INPUT_KEY_T},
    {"u", INPUT_KEY_U}, {"v", INPUT_KEY_V},
    {"w", INPUT_KEY_W}, {"x", INPUT_KEY_X},
    {"y", INPUT_KEY_Y}, {"z", INPUT_KEY_Z},
    {"1", INPUT_KEY_1}, {"2", INPUT_KEY_2},
    {"3", INPUT_KEY_3}, {"4", INPUT_KEY_4},
    {"5", INPUT_KEY_5}, {"6", INPUT_KEY_6},
    {"7", INPUT_KEY_7}, {"8", INPUT_KEY_8},
    {"9", INPUT_KEY_9}, {"0", INPUT_KEY_0},
    {"enter", INPUT_KEY_ENTER}, {"escape", INPUT_KEY_ESCAPE},
    {"backspace", INPUT_KEY_BACKSPACE}, {"tab", INPUT_KEY_TAB},
    {"space", INPUT_KEY_SPACE}, {"f1", INPUT_KEY_F1},
    {"f2", INPUT_KEY_F2}, {"f3", INPUT_KEY_F3},
    {"f4", INPUT_KEY_F4}, {"f5", INPUT_KEY_F5},
    {"f6", INPUT_KEY_F6}, {"f7", INPUT_KEY_F7},
    {"f8", INPUT_KEY_F8}, {"f9", INPUT_KEY_F9},
    {"f10", INPUT_KEY_F10}, {"f11", INPUT_KEY_F11},
    {"f12", INPUT_KEY_F12}, {"right", INPUT_KEY_RIGHT},
    {"left", INPUT_KEY_LEFT}, {"down", INPUT_KEY_DOWN},
    {"up", INPUT_KEY_UP}, {"lctrl", INPUT_KEY_LCTRL},
    {"lshift", INPUT_KEY_LSHIFT}, {"lalt", INPUT_KEY_LALT},
    {"rctrl", INPUT_KEY_RCTRL}, {"rshift", INPUT_KEY_RSHIFT},
    {"ralt", INPUT_KEY_RALT},
    {"pad-south", INPUT_PAD_SOUTH},
    {"pad-east", INPUT_PAD_EAST},
    {"pad-west", INPUT_PAD_WEST},
    {"pad-north", INPUT_PAD_NORTH},
    {"pad-back", INPUT_PAD_BACK},
    {"pad-guide", INPUT_PAD_GUIDE},
    {"pad-start", INPUT_PAD_START},
    {"pad-left-stick", INPUT_PAD_LEFT_STICK},
    {"pad-right-stick", INPUT_PAD_RIGHT_STICK},
    {"pad-left-shoulder", INPUT_PAD_LEFT_SHOULDER},
    {"pad-right-shoulder", INPUT_PAD_RIGHT_SHOULDER},
    {"pad-up", INPUT_PAD_UP},
    {"pad-down", INPUT_PAD_DOWN},
    {"pad-left", INPUT_PAD_LEFT},
    {"pad-right", INPUT_PAD_RIGHT}
};

/* Accepts one optional mirror with positive dimensions and unit-range colours. */
static course_status_t course_set_panel(course_t *out, const course_words_t *words);

/* Reads one physical line. eof is true when the last byte has been consumed. */
static course_status_t course_read_line(char *text, bool *eof, FILE *file);

/* Splits on whitespace and ignores everything after a comment marker. */
static course_status_t course_split_words(course_words_t *out, char *line);

/* Parses and applies one nonempty record. */
static course_status_t course_apply_record(course_t *out, course_words_t *words);

/* Appends one box with a rotation that preserves its axis-aligned collider. */
static course_status_t course_add_prop(course_t *out, const course_words_t *words);

/* Records the unique player spawn. */
static course_status_t course_set_player(course_t *out, const course_words_t *words);

/* Append a stationary square step with an independent height and no rotation. */
static course_status_t course_add_step(course_t *out, const course_words_t *words);

/* Appends an axis binding for a key pair or a mouse axis. */
static course_status_t course_add_axis(course_t *out, const course_words_t *words);

/* Appends a named key-press binding. */
static course_status_t course_add_edge(course_t *out, const course_words_t *words);

/* Writes the mapped value on success. An unknown word leaves out unchanged. */
static bool course_find_name(int *out, const char *word, const course_name_t *table, size_t count);

/* Reads count complete finite float tokens into out. */
static bool course_read_numbers(float *out, char *const *items, size_t count);

/* Normalizes four quaternion components. Rejects zero or unrepresentable length. */
static bool course_read_rotation(quat_t *out, char *const *items);

/* True when each rotated basis axis is parallel to a coordinate axis. */
static bool course_preserves_box(quat_t rotation);

/* Validates required records at EOF. */
static course_status_t course_finish(const course_t *course);

/* Parses a bounded stream and reports the failing physical line. */
static course_status_t course_read_stream(course_t *out, size_t *line, FILE *file);

static const course_record_t COURSE_RECORDS[] = {
    { .name = "player", .apply = course_set_player },
    { .name = "rock", .apply = course_add_prop, .skin = COURSE_SKIN_ROCK },
    { .name = "crate", .apply = course_add_prop, .skin = COURSE_SKIN_CRATE },
    { .name = "push-crate", .apply = course_add_prop, .skin = COURSE_SKIN_CRATE,
      .push_target = true },
    { .name = "panel", .apply = course_set_panel },
    { .name = "step", .apply = course_add_step },
    { .name = "axis", .apply = course_add_axis },
    { .name = "edge", .apply = course_add_edge }
};

course_status_t course_load(course_t *out, size_t *line, const char *path)
{
    if (out == NULL || line == NULL || path == NULL)
        return COURSE_ERR_ARG;
    *line = 0;
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return COURSE_ERR_IO;
    *out = (course_t){ .push_prop = COURSE_MAX_PROPS };
    course_status_t status = course_read_stream(out, line, file);
    int closed = fclose(file);
    return closed == 0 ? status : COURSE_ERR_IO;
}

const char *course_message(course_status_t status)
{
    static const char *const messages[] = {
        [COURSE_OK] = "ok",
        [COURSE_ERR_ARG] = "invalid course loader argument",
        [COURSE_ERR_IO] = "cannot read course file",
        [COURSE_ERR_RECORD] = "unknown record type",
        [COURSE_ERR_FIELDS] = "invalid record fields",
        [COURSE_ERR_LIMIT] = "course capacity exceeded",
        [COURSE_ERR_INCOMPLETE] = "course requires a player, a prop, an axis and an edge"
    };
    return (size_t)status < COURSE_COUNT(messages) ? messages[status] : "unknown course error";
}

static course_status_t course_read_stream(course_t *out, size_t *line, FILE *file)
{
    assert(out != NULL && line != NULL && file != NULL);
    for (*line = 1; *line <= COURSE_MAX_LINES + 1; ++*line) {
        char text[COURSE_LINE_BYTES] = {0};
        bool eof = false;
        course_status_t status = course_read_line(text, &eof, file);
        if (status != COURSE_OK)
            return status;
        bool has_bytes = text[0] != '\0';
        if (*line > COURSE_MAX_LINES && (has_bytes || !eof))
            return COURSE_ERR_LIMIT;
        course_words_t words = {0};
        status = course_split_words(&words, text);
        if (status == COURSE_OK && words.count != 0)
            status = course_apply_record(out, &words);
        if (status != COURSE_OK)
            return status;
        if (eof) {
            *line += has_bytes;
            return course_finish(out);
        }
    }
    return COURSE_ERR_LIMIT;
}

static course_status_t course_read_line(char *text, bool *eof, FILE *file)
{
    assert(text != NULL && eof != NULL && file != NULL);
    for (size_t i = 0; i < COURSE_LINE_BYTES; i++) {
        int byte = fgetc(file);
        if (byte == '\n' || byte == EOF) {
            *eof = byte == EOF;
            return ferror(file) ? COURSE_ERR_IO : COURSE_OK;
        }
        if (byte == 0)
            return COURSE_ERR_FIELDS;
        if (i == COURSE_LINE_BYTES - 1)
            return COURSE_ERR_LIMIT;
        text[i] = (char)byte;
    }
    return COURSE_ERR_LIMIT;
}

static course_status_t course_split_words(course_words_t *out, char *line)
{
    assert(out != NULL && line != NULL);
    bool in_word = false;
    for (size_t i = 0; i < COURSE_LINE_BYTES && line[i] != '\0'; i++) {
        if (line[i] == '#') {
            line[i] = '\0';
            break;
        }
        if (isspace((unsigned char)line[i])) {
            line[i] = '\0';
            in_word = false;
            continue;
        }
        if (in_word)
            continue;
        if (out->count == COURSE_COUNT(out->items))
            return COURSE_ERR_FIELDS;
        out->items[out->count++] = line + i;
        in_word = true;
    }
    return COURSE_OK;
}

static bool course_find_name(int *out, const char *word, const course_name_t *table, size_t count)
{
    assert(out != NULL && word != NULL && table != NULL);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(word, table[i].name) != 0)
            continue;
        *out = table[i].value;
        return true;
    }
    return false;
}

static course_status_t course_apply_record(course_t *out, course_words_t *words)
{
    assert(out != NULL && words != NULL && words->count != 0);
    for (size_t i = 0; i < COURSE_COUNT(COURSE_RECORDS); i++) {
        const course_record_t *record = &COURSE_RECORDS[i];
        if (strcmp(words->items[0], record->name) != 0)
            continue;
        words->record = record;
        return record->apply(out, words);
    }
    return COURSE_ERR_RECORD;
}

static bool course_read_numbers(float *out, char *const *items, size_t count)
{
    assert(out != NULL && items != NULL);
    for (size_t i = 0; i < count; i++) {
        char *end = NULL;
        errno = 0;
        float value = strtof(items[i], &end);
        if (end == items[i] || *end != '\0' || errno == ERANGE || !isfinite(value))
            return false;
        out[i] = value;
    }
    return true;
}

static bool course_read_rotation(quat_t *out, char *const *items)
{
    assert(out != NULL && items != NULL);
    enum { COURSE_QX, COURSE_QY, COURSE_QZ, COURSE_QW, COURSE_COMPONENTS };
    float q[COURSE_COMPONENTS] = {0};
    bool valid = course_read_numbers(q, items, COURSE_COMPONENTS);
    if (!valid)
        return false;
    quat_t rotation = { .imaginary = {q[COURSE_QX], q[COURSE_QY], q[COURSE_QZ]},
                        .w = q[COURSE_QW] };
    quat_status_t status = quat_normalize(out, rotation);
    return status == QUAT_OK;
}

static bool course_preserves_box(quat_t rotation)
{
    mat4_t matrix = quat_matrix(rotation);
    const vec3_t axes[] = {mat_right(matrix), mat_up_axis(matrix), mat_forward(matrix)};
    for (size_t i = 0; i < COURSE_COUNT(axes); i++) {
        vec3_t v = axes[i];
        float sum = fabsf(v.x) + fabsf(v.y) + fabsf(v.z);
        if (fabsf(sum - 1.0f) > COURSE_AXIS_TOLERANCE)
            return false;
    }
    return true;
}

static course_status_t course_set_player(course_t *out, const course_words_t *words)
{
    enum { COURSE_FIRST_COORD = 1, COURSE_COORDS = 2, COURSE_PLAYER_ROTATION = 3 };
    assert(out != NULL && words != NULL);
    if (words->count != COURSE_PLAYER_FIELDS || out->has_player)
        return COURSE_ERR_FIELDS;
    float coords[COURSE_COORDS] = {0};
    bool position = course_read_numbers(coords, words->items + COURSE_FIRST_COORD, COURSE_COORDS);
    char *const *rotation = words->items + COURSE_PLAYER_ROTATION;
    bool rotated = course_read_rotation(&out->player_rotation, rotation);
    if (!position || !rotated)
        return COURSE_ERR_FIELDS;
    out->has_player = true;
    out->player_x = coords[0];
    out->player_z = coords[1];
    return COURSE_OK;
}

static course_status_t course_add_prop(course_t *out, const course_words_t *words)
{
    enum { COURSE_X, COURSE_Z, COURSE_SCALE, COURSE_DIMENSIONS };
    enum { COURSE_PROP_X = 1, COURSE_DYNAMIC = COURSE_PROP_X + COURSE_DIMENSIONS, COURSE_ROTATION };
    assert(out != NULL && words != NULL);
    if (out->prop_count == COURSE_MAX_PROPS)
        return COURSE_ERR_LIMIT;
    if (words->count != COURSE_PROP_FIELDS)
        return COURSE_ERR_FIELDS;
    float dims[COURSE_DIMENSIONS] = {0};
    bool valid = course_read_numbers(dims, words->items + COURSE_PROP_X, COURSE_DIMENSIONS);
    if (!valid || dims[COURSE_SCALE] <= 0)
        return COURSE_ERR_FIELDS;
    const char *flag = words->items[COURSE_DYNAMIC];
    bool moves = strcmp(flag, "1") == 0;
    if (!moves && strcmp(flag, "0") != 0)
        return COURSE_ERR_FIELDS;
    const course_record_t *record = words->record;
    float scale = dims[COURSE_SCALE];
    course_prop_t prop = { .skin = record->skin,
                           .x_m = dims[COURSE_X], .z_m = dims[COURSE_Z],
                           .size_m = vec_make(scale, scale, scale), .dynamic = moves };
    bool rotated = course_read_rotation(&prop.rotation, words->items + COURSE_ROTATION);
    if (!rotated || !course_preserves_box(prop.rotation))
        return COURSE_ERR_FIELDS;
    if (record->push_target) {
        if (!moves || out->push_prop != COURSE_MAX_PROPS)
            return COURSE_ERR_FIELDS;
        out->push_prop = out->prop_count;
    }
    out->props[out->prop_count++] = prop;
    return COURSE_OK;
}

static course_status_t course_set_panel(course_t *out, const course_words_t *words)
{
    enum { PANEL_X, PANEL_Z, WIDTH, HEIGHT, DEPTH, RED, GREEN, BLUE, MIX, PANEL_VALUES };
    assert(out && words);
    float values[PANEL_VALUES] = {0};
    if (out->has_panel || words->count != COURSE_PANEL_FIELDS ||
        !course_read_numbers(values, words->items + 1, PANEL_VALUES))
        return COURSE_ERR_FIELDS;
    if (values[WIDTH] <= 0 || values[HEIGHT] <= 0 || values[DEPTH] <= 0)
        return COURSE_ERR_FIELDS;
    for (size_t i = RED; i <= MIX; ++i) {
        if (values[i] < 0 || values[i] > 1)
            return COURSE_ERR_FIELDS;
    }
    out->panel = (course_panel_t){
        .x_m = values[PANEL_X], .z_m = values[PANEL_Z],
        .size_m = vec_make(values[WIDTH], values[HEIGHT], values[DEPTH]),
        .tint = vec_make(values[RED], values[GREEN], values[BLUE]), .mix = values[MIX]
    };
    out->has_panel = true;
    return COURSE_OK;
}

static course_status_t course_add_step(course_t *out, const course_words_t *words)
{
    enum { COURSE_STEP_X, COURSE_STEP_Z, COURSE_STEP_WIDTH, COURSE_STEP_HEIGHT, COURSE_STEP_DIMS };
    assert(out && words && out->prop_count <= COURSE_MAX_PROPS);
    if (out->prop_count == COURSE_MAX_PROPS)
        return COURSE_ERR_LIMIT;
    float dims[COURSE_STEP_DIMS] = {0};
    if (words->count != COURSE_STEP_DIMS + 1 ||
        !course_read_numbers(dims, words->items + 1, COURSE_STEP_DIMS))
        return COURSE_ERR_FIELDS;
    float width = dims[COURSE_STEP_WIDTH];
    float height = dims[COURSE_STEP_HEIGHT];
    if (width <= 0 || height <= 0)
        return COURSE_ERR_FIELDS;
    out->props[out->prop_count++] = (course_prop_t){
        .skin = COURSE_SKIN_CRATE, .x_m = dims[COURSE_STEP_X], .z_m = dims[COURSE_STEP_Z],
        .size_m = vec_make(width, height, width), .rotation = quat_identity()
    };
    return COURSE_OK;
}

static course_status_t course_add_axis(course_t *out, const course_words_t *words)
{
    enum { COURSE_ACTION = 1, COURSE_SOURCE, COURSE_POSITIVE, COURSE_NEGATIVE };
    assert(out != NULL && words != NULL);
    if (out->axis_count == COURSE_MAX_BINDINGS)
        return COURSE_ERR_LIMIT;
    if (words->count < COURSE_SINGLE_AXIS_FIELDS)
        return COURSE_ERR_FIELDS;
    int action = 0;
    bool found_action = COURSE_LOOKUP(&action, words->items[COURSE_ACTION], COURSE_AXES);
    int source = 0;
    bool found_source = COURSE_LOOKUP(&source, words->items[COURSE_SOURCE], COURSE_SOURCES);
    if (!found_action || !found_source)
        return COURSE_ERR_FIELDS;
    input_axis_bind_t bind = { .action = (size_t)action, .source = (input_source_t)source };
    if (source == INPUT_SOURCE_KEYS) {
        if (words->count != COURSE_KEY_AXIS_FIELDS)
            return COURSE_ERR_FIELDS;
        int pos = 0;
        bool found_pos = COURSE_LOOKUP(&pos, words->items[COURSE_POSITIVE], COURSE_KEYS);
        int neg = 0;
        bool found_neg = COURSE_LOOKUP(&neg, words->items[COURSE_NEGATIVE], COURSE_KEYS);
        if (!found_pos || !found_neg || pos == neg)
            return COURSE_ERR_FIELDS;
        bind.positive = (input_key_t)pos;
        bind.negative = (input_key_t)neg;
    } else if (words->count != COURSE_SINGLE_AXIS_FIELDS) {
        return COURSE_ERR_FIELDS;
    }
    /* A signed axis or a mouse delta can leave the vehicle brake's [0, 1] range. */
    bool button = bind.source == INPUT_SOURCE_KEYS && bind.negative == INPUT_KEY_NONE;
    bool trigger = bind.source == INPUT_SOURCE_PAD_LEFT_TRIGGER ||
                   bind.source == INPUT_SOURCE_PAD_RIGHT_TRIGGER;
    if ((bind.action == DEMO_ACTION_PARKING_BRAKE && !button) ||
        (bind.action == DEMO_ACTION_BRAKE && !button && !trigger))
        return COURSE_ERR_FIELDS;
    out->axes[out->axis_count++] = bind;
    return COURSE_OK;
}

static course_status_t course_add_edge(course_t *out, const course_words_t *words)
{
    enum { COURSE_ACTION = 1, COURSE_KEY };
    assert(out != NULL && words != NULL);
    if (out->edge_count == COURSE_MAX_BINDINGS)
        return COURSE_ERR_LIMIT;
    if (words->count != COURSE_EDGE_FIELDS)
        return COURSE_ERR_FIELDS;
    int action = 0;
    bool found_action = COURSE_LOOKUP(&action, words->items[COURSE_ACTION], COURSE_EDGES);
    int key = 0;
    bool found_key = COURSE_LOOKUP(&key, words->items[COURSE_KEY], COURSE_KEYS);
    if (!found_action || !found_key || key == INPUT_KEY_NONE)
        return COURSE_ERR_FIELDS;
    out->edges[out->edge_count++] = (input_edge_bind_t){ .action = (size_t)action,
                                                        .key = (input_key_t)key };
    return COURSE_OK;
}

static course_status_t course_finish(const course_t *course)
{
    assert(course != NULL);
    if (!course->has_player || course->prop_count == 0 ||
        course->axis_count == 0 || course->edge_count == 0)
        return COURSE_ERR_INCOMPLETE;
    return COURSE_OK;
}
