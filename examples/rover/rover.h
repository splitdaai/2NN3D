#ifndef ROVER_ROVER_H
#define ROVER_ROVER_H

#include <stdbool.h>
#include <stdint.h>

#include "demo.h"
#include "nn3d/id.h"
#include "nn3d/menu.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d/quality.h"
#include "nn3d/timestep.h"
#include "nn3d/window.h"
#include "turf.h"

enum {
    ROVER_SIM_HZ = 60,
    ROVER_PAUSE_KEYS = 2,
    ROVER_PAUSE_COMMANDS = 2, /* Resume and marker settings. */
    ROVER_PAUSE_ROWS = ROVER_PAUSE_KEYS + ROVER_PAUSE_COMMANDS,
    ROVER_PAUSE_GLYPHS = 9, /* CAMERA plus A-Z during capture. */
    ROVER_PAUSE_VERTICES = ROVER_PAUSE_GLYPHS * HUD_GLYPH_VERTICES + HUD_RECT_VERTICES
};

enum {
    ROVER_MARKER_SHOW,
    ROVER_MARKER_SIZE,
    ROVER_MARKER_TINT,
    ROVER_MARKER_BACK,
    ROVER_MARKER_ROWS
};

enum { ROVER_LOD_FINE = 0, ROVER_LOD_TRIM, ROVER_LOD_BOX };

typedef enum {
    ROVER_OK = 0,
    ROVER_ERR_ARG = -1,
    ROVER_ERR_WINDOW = -2,
    ROVER_ERR_BOOT = -3,
    ROVER_ERR_STEP = -4,
    ROVER_ERR_DRAW = -5,
    ROVER_ERR_SETTINGS = -6
} rover_status_t;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define ROVER_TRY(expr)                       \
    do {                                      \
        rover_status_t rover_try_s_ = (expr); \
        if (rover_try_s_ != ROVER_OK)         \
            return rover_try_s_;              \
    } while (0)

/* The menu borrows these rows and the active course's key fields while paused. */
typedef struct {
    menu_t menu;
    menu_page_t page;
    menu_item_t rows[ROVER_PAUSE_ROWS];
    menu_page_t marker;
    menu_item_t options[ROVER_MARKER_ROWS];
    input_key_t *bindings[ROVER_PAUSE_KEYS];
    vec3_t vertices[ROVER_PAUSE_ROWS * ROVER_PAUSE_VERTICES];
    float pointer_x;
    float pointer_y;
    bool pointer;
    bool open;
} rover_pause_t;

/* The playable program. window is owned. The engine objects live in this
 * struct and the demo borrows them, asset_root included. prev_ns is the
 * last frame's clock sample. titled_chase and titled_colliders are the state the window
 * title last showed. An empty settings_path disables writes for this session. */
typedef struct {
    struct convoy *convoy;
    window_t *window;
    input_t input;
    scene_t scene;
    scene_t presentation;
    scene_detail_t crate_detail; /* Borrowed by presentation only. */
    bool lean_lod;
    float render_alpha;
    quality_t quality;
    uint64_t quality_prev_ns; /* Start of the previous measured scene. */
    bool show_impacts;
    nn_ref_t gate_node; /* The preview owns this root and its trigger while enabled. */
    nn_ref_t gate_body;
    nn_ref_t gate_player; /* Borrowed for matching this player's crossings and impacts. */
    const char *gate_event; /* Latest player crossing since reset. */
    const char *impact_label; /* A static label for the latest held contact. */
    float impact_notice_s;
    physics_world_t physics;
    camera_t camera;
    control_t control;
    renderer_t renderer;
    turf_t *turf; /* Lazy grass preview. */
    render_post_t vignette;
    render_post_t grayscale; /* Built on demand by the game. */
    timestep_t timestep;
    demo_t demo;
    rover_pause_t pause;
    char asset_root[PATH_BYTES];
    char settings_path[PATH_BYTES];
    uint64_t prev_ns;
    bool renderer_ready;
    bool titled_chase;
    bool titled_colliders;
} rover_t;

/* Startup choices for the game. A zeroed configuration runs a rigid scripted view. */
typedef struct {
    bool interactive;
    bool camera_motion;
} rover_options_t;

/* Opens the window and loads the demo. Interactive play captures the mouse and
 * restores camera settings. Scripted runs never access the user directory.
 * Reports the cause on stderr when it fails.
 * Fails with ROVER_ERR_ARG on NULL, ROVER_ERR_WINDOW when the window will
 * not open, ROVER_ERR_BOOT when the engine or the demo fails to start.
 * A failure releases everything it acquired. Pair with rover_deinit. */
rover_status_t rover_init(rover_t *rover, rover_options_t options);

/* Enable a two-driver session once after boot. Discard the game on failure. */
rover_status_t rover_enable_multiplayer(rover_t *rover);

/* Enables the optional grayscale scene pass. Requires an initialized rover. */
rover_status_t rover_enable_grayscale(rover_t *rover);

/* Releases everything rover_init acquired. Safe on NULL, a zeroed rover,
 * or after a failed init. */
void rover_deinit(rover_t *rover);

/* Runs one presented frame from wall-clock time: input, as many fixed
 * steps as are due, draw, swap. *out_quit is true when the player asked to
 * leave. Fails with ROVER_ERR_ARG on NULL, ROVER_ERR_STEP when the
 * simulation fails, ROVER_ERR_DRAW when the frame cannot be drawn. */
rover_status_t rover_frame(rover_t *rover, bool *out_quit);

/* Runs exactly one fixed simulation step with the current input and no
 * drawing, so a scripted run is deterministic.
 * Fails with ROVER_ERR_ARG on NULL and ROVER_ERR_STEP when it fails. */
rover_status_t rover_tick(rover_t *rover);

/* Draws the scene to the back buffer without presenting it.
 * Fails with ROVER_ERR_ARG on NULL and ROVER_ERR_DRAW when it fails. */
rover_status_t rover_draw(rover_t *rover, bool colliders);

/* Pause the live Rover with Tab. Invalid arguments give ROVER_ERR_ARG.
 * Menu errors give ROVER_ERR_STEP. The closing frame is consumed. */
rover_status_t rover_pause_step(rover_t *rover, float elapsed_s);

/* Paint the pause overlay for the live Rover. A NULL game gives ROVER_ERR_ARG.
 * Overlay failures give ROVER_ERR_DRAW. */
rover_status_t rover_pause_draw(rover_t *rover, hud_view_t view);

/* Paint solo driving prompts from the current presentation. A NULL game gives
 * ROVER_ERR_ARG. Invalid scene state or a failed draw gives ROVER_ERR_DRAW. */
rover_status_t rover_draw_prompt(rover_t *rover, hud_view_t view);

/* Seconds since the previous frame. Updates the clock sample. */
float rover_elapsed_s(rover_t *rover);

#endif /* ROVER_ROVER_H */
