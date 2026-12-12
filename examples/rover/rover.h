#ifndef ROVER_ROVER_H
#define ROVER_ROVER_H

#include <stdbool.h>
#include <stdint.h>

#include "demo.h"
#include "nn3d/id.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d/timestep.h"
#include "nn3d/window.h"

enum { ROVER_SIM_HZ = 60 };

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
    float render_alpha;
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
    render_post_t grayscale; /* Built on demand by the game. */
    timestep_t timestep;
    demo_t demo;
    char asset_root[PATH_BYTES];
    char settings_path[PATH_BYTES];
    uint64_t prev_ns;
    bool renderer_ready;
    bool titled_chase;
    bool titled_colliders;
} rover_t;

/* Opens the window and loads the demo. Interactive play captures the mouse and
 * restores camera settings. Scripted runs never access the user directory.
 * Reports the cause on stderr when it fails.
 * Fails with ROVER_ERR_ARG on NULL, ROVER_ERR_WINDOW when the window will
 * not open, ROVER_ERR_BOOT when the engine or the demo fails to start.
 * A failure releases everything it acquired. Pair with rover_deinit. */
rover_status_t rover_init(rover_t *rover, bool interactive);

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

/* Seconds since the previous frame. Updates the clock sample. */
float rover_elapsed_s(rover_t *rover);

#endif /* ROVER_ROVER_H */
