#ifndef ROVER_ROVER_H
#define ROVER_ROVER_H

#include <stdbool.h>
#include <stdint.h>

#include "demo.h"
#include "nn3d/dogeos.h"
#ifdef NN3D_ROVER_MATCH
#include "nn3d/dogeos_match.h"
#endif
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
#include "nn3d/dogeos_desktop.h"
#endif
#include "nn3d/gpu_schedule.h"
#include "nn3d/id.h"
#include "nn3d/menu.h"
#include "nn3d/mesh_stream.h"
#include "nn3d/path.h"
#include "nn3d/preferences.h"
#include "nn3d/render.h"
#include "nn3d/quality.h"
#include "nn3d/timestep.h"
#include "nn3d/window.h"
#include "turf.h"

enum {
    ROVER_SIM_HZ = 60,
    ROVER_PAUSE_KEYS = 2,
    ROVER_PAUSE_COMMANDS = 2, /* Resume and marker settings. */
    ROVER_PAUSE_PADS = 2,
    ROVER_PAUSE_BINDINGS = ROVER_PAUSE_KEYS + ROVER_PAUSE_PADS,
    ROVER_PAUSE_ROWS = ROVER_PAUSE_BINDINGS + ROVER_PAUSE_COMMANDS,
    ROVER_PAUSE_GLYPHS = 15, /* CAMERA PAD with NORTH. */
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

#define ROVER_CHASE "chase"
#define ROVER_FREE "free"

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
    input_key_t *bindings[ROVER_PAUSE_BINDINGS];
    const menu_binding_rule_t *rules[ROVER_PAUSE_BINDINGS];
    vec3_t vertices[ROVER_PAUSE_ROWS * ROVER_PAUSE_VERTICES];
    float pointer_x;
    float pointer_y;
    bool pointer;
    bool open;
} rover_pause_t;

/* A closing event supplies the static notice shown while idle. */
typedef struct {
    bool live;
#ifdef NN3D_ROVER_MATCH
    dogeos_match_t *match;
    dogeos_match_phase_t phase;
#endif
#ifdef NN3D_ROVER_DOGEOS_DESKTOP
    dogeos_desktop_t *desktop;
#endif
    union {
        dogeos_fixture_t fixture;
        dogeos_t online;
    };
    const char *notice;
} rover_login_t;

/* The playable program. window is owned. The engine objects live in this
 * struct and the demo borrows them, asset_root included. prev_ns is the
 * last frame's clock sample. The titled fields are the state the window title last showed.
 * Scripted runs leave preferences zeroed to skip user storage. */
typedef struct {
    struct convoy *convoy;
    window_t *window;
    input_t input;
    scene_t scene;
    scene_t presentation;
    scene_detail_t crate_detail; /* Borrowed by presentation only. */
    mesh_stream_t *pages;
    bool stream_lod;
    bool predict_lod;
    bool lookahead;
    bool lean_lod;
    gpu_schedule_t uploads;
    uint64_t warm_limit_ns; /* Zero when no optional work is left. */
    float render_alpha;
    quality_t quality;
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
    indirect_field_t field;
    indirect_t indirect;
    struct rover_bounce *bounce; /* Owned only in the moving lamp preview. */
    timestep_t timestep;
    demo_t demo;
    rover_pause_t pause;
    rover_login_t login;
    char asset_root[PATH_BYTES];
    preferences_t preferences;
    uint64_t prev_ns;
    bool renderer_ready;
    bool titled_chase;
    bool titled_colliders;
    bool titled_persistent;
} rover_t;

/* Startup choices for the game. A zeroed configuration runs a rigid scripted view. */
typedef struct {
    bool meshlets;
    bool multiplayer;
    bool interactive;
    bool camera_motion;
    bool planar;
    bool hybrid_reflections;
    planar_preset_t planar_preset;
    scene_grain_t grain;
} rover_options_t;

/* Opens the window and loads the demo. Interactive play captures the mouse and
 * restores preferences. Scripted runs never access the user directory.
 * Reports the cause on stderr when it fails.
 * Fails with ROVER_ERR_ARG on NULL, ROVER_ERR_WINDOW when the window will
 * not open, ROVER_ERR_BOOT when the engine or the demo fails to start.
 * A failure releases everything it acquired. Pair with rover_deinit. */
rover_status_t rover_init(rover_t *rover, rover_options_t options);

/* Enable a two-driver session once after boot. Discard the game on failure. */
rover_status_t rover_enable_multiplayer(rover_t *rover);

/* Enables the optional grayscale scene pass. Requires an initialized rover. */
rover_status_t rover_enable_grayscale(rover_t *rover);

typedef struct {
    bool probes;
    bool baked;
    bool live;
    bool reflection;
} rover_indirect_t;

enum { ROVER_PUSH_PROXY = 1 };

/* Bind the live proxy to the current course on startup or after a scene rebuild. */
rover_status_t rover_attach_push_proxy(const rover_t *rover, indirect_t *light);

/* Configure the starting lane once after boot. Reflection starts with a metallic finish. */
rover_status_t rover_enable_indirect(rover_t *rover, rover_indirect_t options);

/* Releases everything rover_init acquired. Safe on NULL, a zeroed rover,
 * or after a failed init. */
void rover_deinit(rover_t *rover);

/* Runs one presented frame from wall-clock time: input, as many fixed
 * steps as are due, draw, swap. *out_quit is true when the player asked to
 * leave. Fails with ROVER_ERR_ARG on NULL, ROVER_ERR_STEP when the
 * simulation fails, ROVER_ERR_DRAW when the frame cannot be drawn. */
rover_status_t rover_frame(rover_t *rover, bool *out_quit);

/* Offer one staged preview upload after submission. Borrow the frame metrics.
 * Missing evidence or insufficient time keeps the on-demand path intact. */
void rover_warm_detail(rover_t *rover, const perf_render_t *draw, uint64_t cpu_ns);

/* Runs exactly one fixed simulation step with the current input and no
 * drawing, so a scripted run is deterministic.
 * Fails with ROVER_ERR_ARG on NULL and ROVER_ERR_STEP when it fails. */
rover_status_t rover_tick(rover_t *rover);

/* Draws the scene to the back buffer without presenting it.
 * Fails with ROVER_ERR_ARG on NULL and ROVER_ERR_DRAW when it fails. */
rover_status_t rover_draw(rover_t *rover, bool colliders);

/* Start the offline fixture in required caller storage. NULL gives ROVER_ERR_ARG. */
rover_status_t rover_login_init(rover_login_t *login);

#if defined(NN3D_ROVER_DOGEOS_WEB) || defined(NN3D_ROVER_DOGEOS_DESKTOP)
/* Bind the configured host when available. Missing hosts leave solo play unchanged. */
rover_status_t rover_login_bind(rover_login_t *login, bool join);
#endif

/* Detach sign-in before releasing the game. NULL is harmless. */
void rover_login_deinit(rover_login_t *login);

/* Handle the current frame. A NULL input pumps a live host while paused.
 * A failed sign-in transition gives ROVER_ERR_STEP. */
rover_status_t rover_login_step(rover_login_t *login, const input_t *input);

/* Format live controls into required storage. An inactive fixture gives an empty label.
 * NULL pointers give ROVER_ERR_ARG. A short buffer gives ROVER_ERR_DRAW. */
rover_status_t rover_login_prompt(char *out, size_t capacity, const rover_login_t *login,
                                  const input_map_t *map);

/* Restore compatible preferences into the required game and camera mode.
 * Invalid storage leaves both unchanged and returns ROVER_ERR_SETTINGS. */
rover_status_t rover_load_settings(rover_t *rover, bool *chase);

/* Save camera changes or completed keyboard remaps. On failure keep playing in memory. */
void rover_update_settings(rover_t *rover, bool before, bool chase, bool rebound);

/* Pause using the course's mapped action. Set rebound when a keyboard binding changes.
 * Invalid arguments give ROVER_ERR_ARG. Menu errors give ROVER_ERR_STEP.
 * The closing frame is consumed. */
rover_status_t rover_pause_step(rover_t *rover, bool *rebound, float elapsed_s);

/* The first ROVER_PAUSE_KEYS rules are saved with the camera mode. */
extern const menu_binding_rule_t ROVER_PAUSE_RULES[ROVER_PAUSE_BINDINGS];

/* Paint the pause overlay for the live Rover. A NULL game gives ROVER_ERR_ARG.
 * Overlay failures give ROVER_ERR_DRAW. */
rover_status_t rover_pause_draw(rover_t *rover, hud_view_t view);

/* Paint solo driving prompts from the current presentation. A NULL game gives
 * ROVER_ERR_ARG. Invalid scene state or a failed draw gives ROVER_ERR_DRAW. */
rover_status_t rover_draw_prompt(rover_t *rover, hud_view_t view);

/* Seconds since the previous frame. Updates the clock sample. */
float rover_elapsed_s(rover_t *rover);

#endif /* ROVER_ROVER_H */
