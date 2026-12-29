#ifndef NN_WINDOW_H
#define NN_WINDOW_H

#include <stdbool.h>
#include <stdint.h>

#include "nn3d/hud.h"

typedef enum {
    WINDOW_OK = 0,
    WINDOW_ERR_ARG = -1,
    WINDOW_ERR_ALLOC = -2,
    WINDOW_ERR_VIDEO = -3
} window_status_t;

typedef struct window window_t;

/* grab_mouse hides the cursor and reports relative motion. */
typedef struct {
    const char *title;
    int32_t width_px;
    int32_t height_px;
    bool grab_mouse;
} window_cfg_t;

/* Opens a window with a current GL context: OpenGL 3.3 core on desktop,
 * OpenGL ES 3.0 (WebGL 2) on the web. Asks for vsync.
 * Fails with WINDOW_ERR_ARG on a bad config.
 * Fails with WINDOW_ERR_ALLOC when the struct cannot be stored.
 * Fails with WINDOW_ERR_VIDEO when the platform refuses the window.
 * On failure *out_window is NULL. window_last_error describes the video failure. */
window_status_t window_create(window_t **out_window, window_cfg_t cfg);

/* Closes the window. Safe on NULL. */
void window_destroy(window_t *window);

/* Opt in to rebuilding WebGL resources in place. On loss (restored == false)
 * discard old handles and keep CPU state. On restoration, reload the GPU assets
 * and return true. A failed rebuild keeps drawing suspended and offers a reload.
 * The callback and borrowed user data must outlive the window. Native is a no-op.
 * Returns ERR_ARG for NULL window or callback, ERR_VIDEO on registration failure. */
typedef bool (*window_context_fn)(void *user, bool restored);
window_status_t window_watch_context(window_t *window, window_context_fn notify, void *user);

/* Drawable size in pixels. Writes 0 for an empty surface or suspended context. */
void window_drawable_size(const window_t *window, int32_t *out_width_px, int32_t *out_height_px);

/* Returns drawable pixels per logical UI unit, or one when no scale is available. */
float window_display_scale(const window_t *window);

/* Multiply window cursor coordinates by this factor for menu hit testing when the
 * HUD uses window_display_scale. A NULL window or unavailable density returns one. */
float window_hud_units_per_point(const window_t *window);

/* Safe distances for hud_layout_cfg_t in those same units. Zero if unavailable or NULL.
 * Query on the main thread after a resize or display change. */
hud_insets_t window_safe_insets(const window_t *window);

/* Presents the back buffer. When the platform refused vsync this also
 * sleeps so the caller's loop does not spin faster than the fallback rate. */
void window_swap(window_t *window);

/* Set the software frame period when there is no native vsync.
 * Zero restores the platform fallback period.
 * Browser presentation follows requestAnimationFrame. */
void window_set_frame_budget(window_t *window, uint64_t budget_ns);

/* True when the swap is paced by the display. */
bool window_has_vsync(const window_t *window);

/* Replaces the title bar text. */
void window_set_title(window_t *window, const char *title);

/* Platform text for the last video failure. Empty when the last call succeeded. */
const char *window_last_error(void);

#endif /* NN_WINDOW_H */
