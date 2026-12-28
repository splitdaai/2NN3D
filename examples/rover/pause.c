/* The pause menu edits the same bindings the driving prompts display. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rover.h"

enum {
    PAUSE_RESUME,
    PAUSE_CAMERA,
    PAUSE_RESET,
    PAUSE_CAMERA_PAD,
    PAUSE_RESET_PAD,
    PAUSE_CAPTURE,
    PAUSE_MARKER,
    PAUSE_SHOW,
    PAUSE_OFF,
    PAUSE_ON,
    PAUSE_SIZE,
    PAUSE_TINT,
    PAUSE_COLOR_CYAN,
    PAUSE_COLOR_GOLD,
    PAUSE_BACK,
    PAUSE_TEXTS,
    PAUSE_BEARING_BYTES = 32,
    PAUSE_ICON_DEFAULT = 3,
    PAUSE_ICON_MAX = 4,
    PAUSE_TIP_CELLS = PAUSE_ICON_MAX + 1,
    /* Reserve a focus column and two spaces even when the panel rounds down. */
    PAUSE_COLUMNS = ROVER_PAUSE_GLYPHS + 3,
    PAUSE_REFERENCE_WIDTH = 1280,
    PAUSE_REFERENCE_HEIGHT = 720
};

static const char *const PAUSE_WORDS[PAUSE_TEXTS] = {
    [PAUSE_RESUME] = "RESUME", [PAUSE_CAMERA] = "CAMERA", [PAUSE_RESET] = "RESET",
    [PAUSE_CAMERA_PAD] = "CAMERA PAD", [PAUSE_RESET_PAD] = "RESET PAD",
    [PAUSE_CAPTURE] = "INPUT", [PAUSE_MARKER] = "MARKER", [PAUSE_SHOW] = "SHOW",
    [PAUSE_OFF] = "OFF", [PAUSE_ON] = "ON", [PAUSE_SIZE] = "SIZE", [PAUSE_TINT] = "TINT",
    [PAUSE_COLOR_CYAN] = "CYAN", [PAUSE_COLOR_GOLD] = "GOLD", [PAUSE_BACK] = "BACK"
};
static const input_key_t PAUSE_LETTERS[] = {
    INPUT_KEY_A, INPUT_KEY_B, INPUT_KEY_C, INPUT_KEY_D, INPUT_KEY_E, INPUT_KEY_F,
    INPUT_KEY_G, INPUT_KEY_H, INPUT_KEY_I, INPUT_KEY_J, INPUT_KEY_K, INPUT_KEY_L,
    INPUT_KEY_M, INPUT_KEY_N, INPUT_KEY_O, INPUT_KEY_P, INPUT_KEY_Q, INPUT_KEY_R,
    INPUT_KEY_S, INPUT_KEY_T, INPUT_KEY_U, INPUT_KEY_V, INPUT_KEY_W, INPUT_KEY_X,
    INPUT_KEY_Y, INPUT_KEY_Z
};
static const input_key_t PAUSE_BUTTONS[] = {
    INPUT_PAD_NORTH, INPUT_PAD_LEFT_SHOULDER, INPUT_PAD_RIGHT_SHOULDER
};
enum {
    PAUSE_LETTER_COUNT = sizeof(PAUSE_LETTERS) / sizeof(PAUSE_LETTERS[0]),
    PAUSE_BUTTON_COUNT = sizeof(PAUSE_BUTTONS) / sizeof(PAUSE_BUTTONS[0])
};
/* Keep the two saved keyboard rules first. The pad rows only edit the live course. */
const menu_binding_rule_t ROVER_PAUSE_RULES[ROVER_PAUSE_BINDINGS] = {
    {.action = DEMO_ACTION_TOGGLE, .label = PAUSE_CAMERA,
     .keys = PAUSE_LETTERS, .key_count = PAUSE_LETTER_COUNT},
    {.action = DEMO_ACTION_RESET, .label = PAUSE_RESET,
     .keys = PAUSE_LETTERS, .key_count = PAUSE_LETTER_COUNT},
    {.action = DEMO_ACTION_TOGGLE, .label = PAUSE_CAMERA_PAD,
     .keys = PAUSE_BUTTONS, .key_count = PAUSE_BUTTON_COUNT},
    {.action = DEMO_ACTION_RESET, .label = PAUSE_RESET_PAD,
     .keys = PAUSE_BUTTONS, .key_count = PAUSE_BUTTON_COUNT}
};
static const float PAUSE_DELAY_S = 0.4f;
static const float PAUSE_REPEAT_S = 0.12f;
static const float PAUSE_DEGREES_PER_RAD = 57.2957795f;
static const float PAUSE_HALF = 0.5f;
static const float PAUSE_FONT = 4;
static const float PAUSE_SMALL_CELL_PX = 3;
static const float PAUSE_MARGIN = 16;
static const float PAUSE_INSET = 2;
static const float PAUSE_CLEARANCE = PAUSE_TIP_CELLS + PAUSE_ICON_MAX;
static const float PAUSE_ROW_HEIGHT = 10;
static const char PAUSE_UNBOUND[] = "-";
static const hud_rect_t PAUSE_PANEL = {.width = 320, .height = 176};
static const vec3_t PAUSE_BACKGROUND = {.x = 0.04f, .y = 0.07f, .z = 0.12f};
static const vec3_t PAUSE_WHITE = {.x = 1, .y = 1, .z = 1};
static const vec3_t PAUSE_GOLD = {.x = 1, .y = 0.8f, .z = 0.25f};
static const vec3_t PAUSE_CYAN = {.x = 0.18f, .y = 0.98f, .z = 1};

typedef struct {
    hud_layout_t hud;
    hud_rect_t panel;
    menu_layout_t rows;
    float marker_padding;
} pause_layout_t;

/* Prepare the root page with only the supported bindings in this course. */
static rover_status_t pause_start(rover_t *rover);
/* Create the marker settings the first time the borrowed pause menu opens. */
static void pause_init_marker(rover_pause_t *pause);
/* Dispatch the active page's action. Propagate navigation failures as step errors. */
static rover_status_t pause_dispatch(rover_pause_t *pause, bool *rebound, menu_frame_t frame,
                                     menu_layout_t rows);
/* Read safe insets from the required live window for both overlays. */
static hud_layout_cfg_t pause_layout_config(const window_t *window);
/* Use one safe rectangle for both hit testing and drawing. */
static bool pause_layout_init(pause_layout_t *out, const window_t *window, hud_view_t view);
/* Fit readable whole-pixel text in the required layout. A tiny safe area may not fit. */
static bool pause_fit_panel(pause_layout_t *layout);
/* Move the menu pointer with the same relative mouse used to look around. */
static void pause_pointer(rover_t *rover, menu_frame_t *frame, hud_rect_t rows);
/* Paint one prompt above the lower safe edge. Invalid drawing gives ROVER_ERR_DRAW. */
static rover_status_t pause_draw_prompt_row(rover_t *rover, hud_view_t view,
                                            const hud_layout_t *layout, bool login);
/* Write a live prompt to required caller storage. A short buffer gives ROVER_ERR_DRAW. */
static rover_status_t pause_format_prompt(const rover_t *rover, char *out, size_t capacity);
/* Write a bearing suffix to required storage. Missing scene state gives ROVER_ERR_DRAW. */
static rover_status_t pause_bearing(const rover_t *rover, char *out, size_t capacity);
/* Read the required push crate's position from the scene being drawn. */
static rover_status_t pause_target(const rover_t *rover, vec3_t *out);
/* Draw the projection of the push crate in the interpolated scene. */
static rover_status_t pause_marker(rover_t *rover, hud_view_t view, const pause_layout_t *layout);
/* Project the borrowed scene's target into the field beside the menu. */
static rover_status_t pause_project(const rover_t *rover, hud_marker_t *out, hud_view_t view,
                                    const pause_layout_t *layout);
/* Get the live presentation's clip transform. A bad camera gives ROVER_ERR_DRAW. */
static rover_status_t pause_clip(const rover_t *rover, mat4_t *out, hud_view_t view);
/* Paint a square centred on a logical HUD coordinate. */
static rover_status_t pause_dot(renderer_t *renderer, hud_view_t view, hud_rect_t dot,
                                 vec3_t color);
/* Submit only the two occupied batches. */
static rover_status_t pause_rows(rover_t *rover, hud_view_t view, menu_layout_t layout);

rover_status_t rover_pause_step(rover_t *rover, bool *rebound, float elapsed_s)
{
    if (!rover || !rebound || !rover->window || !isfinite(elapsed_s) || elapsed_s < 0)
        return ROVER_ERR_ARG;
    *rebound = false;
    rover_pause_t *pause = &rover->pause;
    bool toggle = input_is_pressed(&rover->input, DEMO_ACTION_PAUSE);
    if (!pause->open) {
        if (toggle)
            return pause_start(rover);
        return ROVER_OK;
    }
    menu_frame_t frame = menu_read_input(&rover->input);
    if (toggle) {
        pause->open = false;
        return ROVER_OK;
    }
    hud_view_t view = {.scale = window_display_scale(rover->window)};
    window_drawable_size(rover->window, &view.width_px, &view.height_px);
    pause_layout_t layout = {0};
    bool visible = pause_layout_init(&layout, rover->window, view);
    if (!visible) {
        if (frame.back)
            pause->open = false;
        return ROVER_OK;
    }
    pause_pointer(rover, &frame, layout.rows.bounds);
    frame.elapsed_s = elapsed_s;
    return pause_dispatch(pause, rebound, frame, layout.rows);
}

rover_status_t rover_pause_draw(rover_t *rover, hud_view_t view)
{
    if (!rover || !rover->window)
        return ROVER_ERR_ARG;
    if (!rover->pause.open)
        return ROVER_OK;
    pause_layout_t layout = {0};
    bool visible = pause_layout_init(&layout, rover->window, view);
    if (!visible)
        return ROVER_OK;
    rover_status_t status = pause_marker(rover, view, &layout);
    if (status != ROVER_OK)
        return status;
    renderer_t *renderer = &rover->renderer;
    render_status_t panel = render_draw_hud_rect(renderer, view, layout.panel, PAUSE_BACKGROUND);
    if (panel != RENDER_OK)
        return ROVER_ERR_DRAW;
    status = pause_rows(rover, view, layout.rows);
    if (status != ROVER_OK || !rover->pause.pointer)
        return status;
    hud_rect_t dot = {.x = rover->pause.pointer_x, .y = rover->pause.pointer_y,
                      .width = layout.rows.pixel_size};
    return pause_dot(renderer, view, dot, PAUSE_GOLD);
}

rover_status_t rover_draw_prompt(rover_t *rover, hud_view_t view)
{
    if (!rover || !rover->window)
        return ROVER_ERR_ARG;
    hud_layout_t layout = {0};
    hud_status_t status = hud_layout_init(&layout, view, pause_layout_config(rover->window));
    if (status != HUD_OK)
        return ROVER_OK;
    ROVER_TRY(pause_draw_prompt_row(rover, view, &layout, false));
    return pause_draw_prompt_row(rover, view, &layout, true);
}

static rover_status_t pause_draw_prompt_row(rover_t *rover, hud_view_t view,
                                            const hud_layout_t *layout, bool login)
{
    assert(rover != NULL);
    assert(layout && layout->scale > 0);
    char prompt[HUD_MAX_CHARS + 1] = {0};
    rover_status_t formatted = login ?
        rover_login_prompt(prompt, sizeof(prompt), &rover->login, &rover->input.map) :
        pause_format_prompt(rover, prompt, sizeof(prompt));
    if (formatted != ROVER_OK || !prompt[0])
        return formatted;
    float pixel = hud_pixel_size(layout, PAUSE_FONT);
    float inset = PAUSE_INSET * pixel;
    float width = (float)strlen(prompt) * (float)HUD_ADVANCE * pixel + inset + inset;
    float height = (float)HUD_ROWS * pixel + inset + inset;
    float margin = PAUSE_MARGIN * layout->scale;
    float bottom = login ? margin + height + inset : margin;
    if (width + margin > layout->safe.width || height + bottom > layout->safe.height)
        return ROVER_OK;
    hud_rect_t box = {.x = PAUSE_MARGIN, .y = bottom / layout->scale,
                      .width = width / layout->scale, .height = height / layout->scale};
    hud_rect_t panel = {0};
    hud_status_t status = hud_anchor(&panel, layout, HUD_BOTTOM_LEFT, box);
    if (status != HUD_OK)
        return ROVER_ERR_DRAW;
    renderer_t *renderer = &rover->renderer;
    render_status_t draw = render_draw_hud_rect(renderer, view, panel, PAUSE_BACKGROUND);
    if (draw != RENDER_OK)
        return ROVER_ERR_DRAW;
    hud_text_style_t style = {.x = panel.x + inset, .y = panel.y + inset,
                              .pixel_size = pixel, .color = PAUSE_WHITE};
    draw = render_draw_hud_text(renderer, view, prompt, style);
    return draw == RENDER_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t pause_start(rover_t *rover)
{
    assert(rover != NULL);
    rover_pause_t *pause = &rover->pause;
    course_t *course = &rover->demo.course;
    pause->rows[0] = (menu_item_t){.kind = MENU_ACTION, .label = PAUSE_RESUME};
    menu_binding_rows_t rows = {
        .items = pause->rows + 1, .bindings = pause->bindings, .rules = pause->rules,
        .capacity = ROVER_PAUSE_BINDINGS
    };
    for (size_t i = 0; i < ROVER_PAUSE_BINDINGS; ++i) {
        menu_status_t added = menu_add_binding(&rows, course->edges, course->edge_count,
                                               &ROVER_PAUSE_RULES[i]);
        if (added != MENU_OK)
            return ROVER_ERR_STEP;
    }
    pause->page = (menu_page_t){.items = pause->rows, .count = 1 + rows.count};
    if (pause->marker.count == 0)
        pause_init_marker(pause);
    pause->rows[pause->page.count] = (menu_item_t){
        .kind = MENU_SUBMENU, .label = PAUSE_MARKER, .child = &pause->marker
    };
    ++pause->page.count;
    menu_cfg_t cfg = {
        .strings = PAUSE_WORDS, .string_count = PAUSE_TEXTS, .capture_text = PAUSE_CAPTURE,
        .bindings = rows.bindings, .binding_count = rows.count,
        .rules = rows.rules, .map = &rover->input.map,
        .delay_s = PAUSE_DELAY_S, .repeat_s = PAUSE_REPEAT_S
    };
    menu_status_t status = menu_init(&pause->menu, cfg, &pause->page);
    if (status != MENU_OK)
        return ROVER_ERR_STEP;
    pause->open = true;
    pause->pointer = false;
    return ROVER_OK;
}

static void pause_init_marker(rover_pause_t *pause)
{
    static const menu_item_t defaults[ROVER_MARKER_ROWS] = {
        [ROVER_MARKER_SHOW] = {.kind = MENU_TOGGLE, .label = PAUSE_SHOW, .value = 1,
                               .first_text = PAUSE_OFF},
        [ROVER_MARKER_SIZE] = {.kind = MENU_SLIDER, .label = PAUSE_SIZE,
                               .value = PAUSE_ICON_DEFAULT,
                               .minimum = 1, .maximum = PAUSE_ICON_MAX, .step = 1},
        [ROVER_MARKER_TINT] = {.kind = MENU_CHOICE, .label = PAUSE_TINT,
                               .first_text = PAUSE_COLOR_CYAN, .maximum = 1},
        [ROVER_MARKER_BACK] = {.kind = MENU_ACTION, .label = PAUSE_BACK}
    };
    _Static_assert((size_t)ROVER_MARKER_ROWS <= (size_t)ROVER_PAUSE_ROWS,
                   "marker rows fit pause storage");
    assert(pause && !pause->marker.count);
    for (size_t i = 0; i < ROVER_MARKER_ROWS; ++i) {
        pause->options[i] = defaults[i];
    }
    pause->marker = (menu_page_t){.items = pause->options, .count = ROVER_MARKER_ROWS};
}

static rover_status_t pause_dispatch(rover_pause_t *pause, bool *rebound, menu_frame_t frame,
                                     menu_layout_t rows)
{
    assert(pause && pause->open);
    menu_event_t event = MENU_NONE;
    menu_status_t status = menu_step(&pause->menu, &event, frame, rows);
    if (status != MENU_OK)
        return ROVER_ERR_STEP;
    if (event == MENU_ACTIVATED && pause->menu.current.page == &pause->marker) {
        menu_frame_t back = {.back = true, .direction = frame.direction};
        status = menu_step(&pause->menu, &event, back, rows);
        if (status != MENU_OK)
            return ROVER_ERR_STEP;
    }
    if (event == MENU_ACTIVATED || event == MENU_CLOSE)
        pause->open = false;
    size_t changed = menu_changed_binding(&pause->menu, event);
    if (changed != NN_NONE) {
        for (size_t i = 0; i < ROVER_PAUSE_KEYS; ++i)
            *rebound |= pause->rules[changed] == &ROVER_PAUSE_RULES[i];
    }
    return ROVER_OK;
}

static hud_layout_cfg_t pause_layout_config(const window_t *window)
{
    assert(window != NULL);
    return (hud_layout_cfg_t){
        .reference_width = PAUSE_REFERENCE_WIDTH, .reference_height = PAUSE_REFERENCE_HEIGHT,
        .user_scale = 1,
        .inset = window_safe_insets(window)
    };
}

static bool pause_layout_init(pause_layout_t *out, const window_t *window, hud_view_t view)
{
    assert(out != NULL);
    assert(window != NULL);
    hud_status_t status = hud_layout_init(&out->hud, view, pause_layout_config(window));
    if (status != HUD_OK)
        return false;
    bool fits = pause_fit_panel(out);
    if (!fits)
        return false;
    /* The remaining safe area keeps the push crate's marker beside the panel. */
    float left = out->panel.x + out->panel.width;
    out->hud.safe.width -= left - out->hud.safe.x;
    out->hud.safe.x = left;
    out->marker_padding = out->rows.pixel_size * PAUSE_CLEARANCE;
    return true;
}

static bool pause_fit_panel(pause_layout_t *out)
{
    assert(out != NULL);
    assert(out->hud.density > 0);
    hud_rect_t safe = out->hud.safe;
    float margin = PAUSE_MARGIN * out->hud.scale;
    float cells = (float)PAUSE_COLUMNS * (float)HUD_ADVANCE + PAUSE_INSET + PAUSE_INSET;
    float height_cells = PAUSE_ROW_HEIGHT * (float)ROVER_PAUSE_ROWS;
    /* Grow small glyphs only while the marker still fits beside the menu. */
    float room = (safe.width * PAUSE_HALF - margin) / (cells + PAUSE_CLEARANCE);
    room = fminf(room, (safe.height - margin) / height_cells);
    float minimum_px = fminf(floorf(room * out->hud.density), PAUSE_SMALL_CELL_PX);
    float pixel = fmaxf(hud_pixel_size(&out->hud, PAUSE_FONT), minimum_px / out->hud.density);
    float minimum_width = pixel * cells;
    float minimum_height = pixel * height_cells;
    if (safe.width - margin < minimum_width || safe.height - margin < minimum_height)
        return false;
    float width = vec_clampf(PAUSE_PANEL.width * out->hud.scale, minimum_width,
                            safe.width - margin);
    float height = vec_clampf(PAUSE_PANEL.height * out->hud.scale, minimum_height,
                             safe.height - margin);
    hud_rect_t box = PAUSE_PANEL;
    box.x = PAUSE_MARGIN;
    box.width = width / out->hud.scale;
    box.height = height / out->hud.scale;
    hud_status_t status = hud_anchor(&out->panel, &out->hud, HUD_LEFT, box);
    if (status != HUD_OK)
        return false;
    hud_rect_t rows = out->panel;
    rows.x += PAUSE_INSET * pixel;
    rows.width -= (PAUSE_INSET + PAUSE_INSET) * pixel;
    out->rows = (menu_layout_t){.bounds = rows, .pixel_size = pixel};
    return true;
}

static void pause_pointer(rover_t *rover, menu_frame_t *frame, hud_rect_t rows)
{
    assert(rover && frame);
    assert(rows.width > 0 && rows.height > 0);
    rover_pause_t *pause = &rover->pause;
    const input_t *input = &rover->input;
    if (frame->key != INPUT_KEY_NONE || frame->direction != MENU_STILL) {
        pause->pointer = false;
        frame->moved = false;
        frame->clicked = false;
        return;
    }
    if (!pause->pointer && !frame->moved)
        frame->clicked = false;
    if (!frame->moved && !frame->clicked)
        return;
    if (!pause->pointer) {
        pause->pointer_x = rows.x + rows.width * PAUSE_HALF;
        pause->pointer_y = rows.y + rows.height * PAUSE_HALF;
    }
    float units = window_hud_units_per_point(rover->window);
    float x = pause->pointer_x + input->delta_x * units;
    float y = pause->pointer_y + input->delta_y * units;
    pause->pointer_x = vec_clampf(x, rows.x, rows.x + rows.width - 1);
    pause->pointer_y = vec_clampf(y, rows.y, rows.y + rows.height - 1);
    frame->x = pause->pointer_x;
    frame->y = pause->pointer_y;
    pause->pointer = true;
}

static rover_status_t pause_format_prompt(const rover_t *rover, char *out, size_t capacity)
{
    assert(rover && out);
    assert(capacity > 0);
    char bearing[PAUSE_BEARING_BYTES] = {0};
    if (rover->demo.course.push_prop < rover->demo.course.prop_count)
        ROVER_TRY(pause_bearing(rover, bearing, sizeof(bearing)));
    const input_map_t *map = &rover->input.map;
    const char *camera = hud_binding_label(map, DEMO_ACTION_TOGGLE);
    const char *reset = hud_binding_label(map, DEMO_ACTION_RESET);
    int bytes = snprintf(out, capacity, "%s %s   %s %s%s",
                         PAUSE_WORDS[PAUSE_CAMERA], camera ? camera : PAUSE_UNBOUND,
                         PAUSE_WORDS[PAUSE_RESET], reset ? reset : PAUSE_UNBOUND, bearing);
    return bytes >= 0 && (size_t)bytes < capacity ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t pause_bearing(const rover_t *rover, char *out, size_t capacity)
{
    assert(rover && out);
    assert(capacity > 0);
    const scene_t *scene = &rover->presentation;
    size_t node = 0;
    scene_status_t status = scene_resolve_ref(scene, &node, rover->camera.node);
    if (status != SCENE_OK)
        return ROVER_ERR_DRAW;
    mat4_t camera = {0};
    status = scene_world(scene, &camera, node);
    if (status != SCENE_OK)
        return ROVER_ERR_DRAW;
    vec3_t target = vec_zero();
    ROVER_TRY(pause_target(rover, &target));
    float angle = hud_bearing(mat_translation(camera), mat_forward(camera), target);
    const char *side = angle > 0 ? "LEFT" : "RIGHT";
    int32_t degrees = (int32_t)roundf(fabsf(angle) * PAUSE_DEGREES_PER_RAD);
    int bytes = 0;
    if (degrees == 0) {
        bytes = snprintf(out, capacity, "   CRATE AHEAD");
    } else {
        bytes = snprintf(out, capacity, "   CRATE %" PRId32 " DEG %s", degrees, side);
    }
    return bytes >= 0 && (size_t)bytes < capacity ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t pause_target(const rover_t *rover, vec3_t *out)
{
    assert(rover && out);
    size_t index = rover->demo.course.push_prop;
    assert(index < rover->demo.course.prop_count);
    size_t node = rover->demo.props[index].node;
    scene_status_t world = scene_world_position(&rover->presentation, out, node);
    return world == SCENE_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t pause_marker(rover_t *rover, hud_view_t view, const pause_layout_t *layout)
{
    assert(rover && layout);
    assert(view.height_px > 0);
    const menu_item_t *options = rover->pause.options;
    const course_t *course = &rover->demo.course;
    if (!options[ROVER_MARKER_SHOW].value || course->push_prop >= course->prop_count)
        return ROVER_OK;
    if (layout->hud.safe.width <= layout->marker_padding + layout->marker_padding)
        return ROVER_OK;
    hud_marker_t mark = {0};
    ROVER_TRY(pause_project(rover, &mark, view, layout));
    float pixel = layout->rows.pixel_size;
    float size = pixel * (float)options[ROVER_MARKER_SIZE].value;
    vec3_t tint = options[ROVER_MARKER_TINT].value ? PAUSE_GOLD : PAUSE_CYAN;
    hud_rect_t dot = {.x = mark.x, .y = mark.y, .width = size};
    ROVER_TRY(pause_dot(&rover->renderer, view, dot, tint));
    if (!mark.clamped)
        return ROVER_OK;
    float offset = pixel * (float)PAUSE_TIP_CELLS;
    dot.x += mark.arrow_x * offset;
    dot.y += mark.arrow_y * offset;
    dot.width = pixel;
    return pause_dot(&rover->renderer, view, dot, tint);
}

static rover_status_t pause_project(const rover_t *rover, hud_marker_t *out, hud_view_t view,
                                    const pause_layout_t *layout)
{
    assert(rover && out && layout);
    vec3_t target = vec_zero();
    ROVER_TRY(pause_target(rover, &target));
    mat4_t clip = {0};
    rover_status_t camera = pause_clip(rover, &clip, view);
    if (camera != ROVER_OK)
        return camera;
    hud_marker_view_t lens = {.clip = clip, .padding = layout->marker_padding};
    hud_status_t status = hud_project(out, &layout->hud, lens, target);
    return status == HUD_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t pause_clip(const rover_t *rover, mat4_t *out, hud_view_t view)
{
    assert(rover && out);
    assert(view.height_px > 0);
    mat4_t eye = {0};
    camera_status_t status = camera_view(&rover->camera, &rover->presentation, &eye);
    if (status != CAMERA_OK)
        return ROVER_ERR_DRAW;
    mat4_t projection = {0};
    float aspect = (float)view.width_px / (float)view.height_px;
    status = camera_projection(&rover->camera, &projection, aspect);
    if (status != CAMERA_OK)
        return ROVER_ERR_DRAW;
    *out = mat_mul(projection, eye);
    return ROVER_OK;
}

static rover_status_t pause_dot(renderer_t *renderer, hud_view_t view, hud_rect_t dot, vec3_t color)
{
    assert(renderer != NULL);
    assert(dot.width > 0);
    dot.x -= dot.width;
    dot.y -= dot.width;
    dot.width += dot.width;
    dot.height = dot.width;
    render_status_t status = render_draw_hud_rect(renderer, view, dot, color);
    return status == RENDER_OK ? ROVER_OK : ROVER_ERR_DRAW;
}

static rover_status_t pause_rows(rover_t *rover, hud_view_t view, menu_layout_t layout)
{
    assert(rover != NULL);
    assert(rover->pause.open);
    rover_pause_t *pause = &rover->pause;
    size_t focus = (ROVER_PAUSE_ROWS - 1) * ROVER_PAUSE_VERTICES;
    menu_layers_t layers = {
        .normal = {.vertices = pause->vertices, .capacity = focus},
        .focused = {.vertices = pause->vertices + focus, .capacity = ROVER_PAUSE_VERTICES}
    };
    menu_status_t status = menu_draw(&pause->menu, &layers, layout);
    if (status != MENU_OK)
        return ROVER_ERR_DRAW;
    renderer_t *renderer = &rover->renderer;
    render_status_t draw = render_draw_hud_batch(renderer, view, &layers.normal, PAUSE_WHITE);
    if (draw != RENDER_OK)
        return ROVER_ERR_DRAW;
    draw = render_draw_hud_batch(renderer, view, &layers.focused, PAUSE_GOLD);
    if (draw != RENDER_OK)
        return ROVER_ERR_DRAW;
    return ROVER_OK;
}
