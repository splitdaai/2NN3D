/* window.c: owns the SDL window, the OpenGL context, and frame pacing. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "nn3d/window.h"

enum {
    WINDOW_ERROR_BYTES = 256,
    WINDOW_DEPTH_BITS = 24,
    WINDOW_FALLBACK_HZ = 60,
    WINDOW_GL_ATTR_COUNT = 6
};

static const uint64_t WINDOW_FALLBACK_FRAME_NS = 1000000000ull / WINDOW_FALLBACK_HZ;

typedef struct {
    SDL_GLAttr attr;
    int value;
} window_gl_attr_t;

/* The context the engine's GL subset needs: 3.3 core on desktop and
 * ES 3.0 where the platform is WebGL 2. */
static const window_gl_attr_t WINDOW_GL_ATTRS[WINDOW_GL_ATTR_COUNT] = {
#if defined(__EMSCRIPTEN__)
    { SDL_GL_CONTEXT_MAJOR_VERSION, 3 },
    { SDL_GL_CONTEXT_MINOR_VERSION, 0 },
    { SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES },
    { SDL_GL_CONTEXT_FLAGS, 0 },
#else
    { SDL_GL_CONTEXT_MAJOR_VERSION, 3 },
    { SDL_GL_CONTEXT_MINOR_VERSION, 3 },
    { SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE },
    { SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG },
#endif
    { SDL_GL_DOUBLEBUFFER, 1 },
    { SDL_GL_DEPTH_SIZE, WINDOW_DEPTH_BITS }
};

/* video_started records that this window holds a video subsystem reference.
 * vsync is false when the platform refused a swap interval; last_swap_ns
 * then paces window_swap. */
struct window {
    SDL_Window *sdl;
    SDL_GLContext gl;
    bool video_started;
    bool vsync;
    uint64_t last_swap_ns;
    uint64_t frame_budget_ns;
};

static char window_error[WINDOW_ERROR_BYTES];

/* Creates the SDL window and context into a zeroed struct. The caller
 * destroys the struct on failure. Fails with WINDOW_ERR_VIDEO. */
static window_status_t window_open(window_t *window, window_cfg_t cfg);

/* Requests every attribute in WINDOW_GL_ATTRS. Fails with WINDOW_ERR_VIDEO. */
static window_status_t window_set_gl(void);

/* Copies the platform error into window_error. */
static void window_store_error(void);

/* Sleeps out the rest of a fallback-rate frame. Only used without vsync. */
static void window_pace(window_t *window);

window_status_t window_create(window_t **out_window, window_cfg_t cfg)
{
    window_error[0] = '\0';
    if (out_window == NULL || cfg.title == NULL)
        return WINDOW_ERR_ARG;
    if (cfg.width_px <= 0 || cfg.height_px <= 0)
        return WINDOW_ERR_ARG;
    *out_window = NULL;

    window_t *window = calloc(1, sizeof(*window));
    if (window == NULL)
        return WINDOW_ERR_ALLOC;
    if (window_open(window, cfg) != WINDOW_OK) {
        window_store_error();
        window_destroy(window);
        return WINDOW_ERR_VIDEO;
    }
    *out_window = window;
    return WINDOW_OK;
}

void window_destroy(window_t *window)
{
    if (window == NULL)
        return;
    if (window->gl != NULL)
        SDL_GL_DestroyContext(window->gl);
    if (window->sdl != NULL)
        SDL_DestroyWindow(window->sdl);
    if (window->video_started)
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    free(window);
}

void window_drawable_size(const window_t *window, int32_t *out_width_px, int32_t *out_height_px)
{
    int width = 0;
    int height = 0;

    if (out_width_px == NULL || out_height_px == NULL)
        return;
    *out_width_px = 0;
    *out_height_px = 0;
    if (window == NULL || window->sdl == NULL)
        return;
    if (!SDL_GetWindowSizeInPixels(window->sdl, &width, &height))
        return;
    *out_width_px = (int32_t)width;
    *out_height_px = (int32_t)height;
}

float window_display_scale(const window_t *window)
{
    if (window == NULL || window->sdl == NULL)
        return 1;
    float scale = SDL_GetWindowDisplayScale(window->sdl);
    return scale > 0 && isfinite(scale) ? scale : 1;
}

float window_hud_units_per_point(const window_t *window)
{
    if (window == NULL || window->sdl == NULL)
        return 1;
    float units = SDL_GetWindowPixelDensity(window->sdl) / window_display_scale(window);
    return isfinite(units) && units > 0 ? units : 1;
}

hud_insets_t window_safe_insets(const window_t *window)
{
    if (!window || !window->sdl)
        return (hud_insets_t){0};
    SDL_Rect safe = {0};
    bool reported = SDL_GetWindowSafeArea(window->sdl, &safe);
    if (!reported)
        return (hud_insets_t){0};
    /* SDL_GetWindowSize requires int outputs in window points. */
    int width = 0;
    int height = 0;
    bool sized = SDL_GetWindowSize(window->sdl, &width, &height);
    if (!sized || width <= 0 || height <= 0 ||
        safe.x < 0 || safe.y < 0 || safe.w <= 0 || safe.h <= 0 ||
        safe.w > width - safe.x || safe.h > height - safe.y)
        return (hud_insets_t){0};
    float units = window_hud_units_per_point(window);
    return (hud_insets_t){
        .left = (float)safe.x * units, .top = (float)safe.y * units,
        .right = (float)(width - safe.x - safe.w) * units,
        .bottom = (float)(height - safe.y - safe.h) * units
    };
}

void window_swap(window_t *window)
{
    if (window == NULL || window->sdl == NULL)
        return;
    SDL_GL_SwapWindow(window->sdl);
    if (!window->vsync)
        window_pace(window);
}

void window_set_frame_budget(window_t *window, uint64_t budget_ns)
{
    if (window != NULL)
        window->frame_budget_ns = budget_ns ? budget_ns : WINDOW_FALLBACK_FRAME_NS;
}

bool window_has_vsync(const window_t *window)
{
    if (window == NULL)
        return false;
    return window->vsync;
}

void window_set_title(window_t *window, const char *title)
{
    if (window == NULL || window->sdl == NULL || title == NULL)
        return;
    SDL_SetWindowTitle(window->sdl, title);
}

const char *window_last_error(void)
{
    return window_error;
}

static window_status_t window_open(window_t *window, window_cfg_t cfg)
{
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE
                          | SDL_WINDOW_HIGH_PIXEL_DENSITY;

    assert(window != NULL);
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
        return WINDOW_ERR_VIDEO;
    window->video_started = true;
    if (window_set_gl() != WINDOW_OK)
        return WINDOW_ERR_VIDEO;
    window->sdl = SDL_CreateWindow(cfg.title, (int)cfg.width_px, (int)cfg.height_px, flags);
    if (window->sdl == NULL)
        return WINDOW_ERR_VIDEO;
    window->gl = SDL_GL_CreateContext(window->sdl);
    if (window->gl == NULL)
        return WINDOW_ERR_VIDEO;
    window->vsync = SDL_GL_SetSwapInterval(1);
    window->last_swap_ns = SDL_GetTicksNS();
    window_set_frame_budget(window, 0);
    /* A refused grab leaves a visible cursor; the window is still usable. */
    if (cfg.grab_mouse)
        SDL_SetWindowRelativeMouseMode(window->sdl, true);
    return WINDOW_OK;
}

static window_status_t window_set_gl(void)
{
    for (size_t idx = 0; idx < (size_t)WINDOW_GL_ATTR_COUNT; idx++) {
        if (!SDL_GL_SetAttribute(WINDOW_GL_ATTRS[idx].attr, WINDOW_GL_ATTRS[idx].value))
            return WINDOW_ERR_VIDEO;
    }
    return WINDOW_OK;
}

static void window_store_error(void)
{
    const char *text = SDL_GetError();

    if (text == NULL || text[0] == '\0')
        text = "video failed";
    snprintf(window_error, (size_t)WINDOW_ERROR_BYTES, "%s", text);
}

static void window_pace(window_t *window)
{
    uint64_t elapsed_ns = SDL_GetTicksNS() - window->last_swap_ns;

    assert(!window->vsync);
    if (elapsed_ns < window->frame_budget_ns)
        SDL_DelayNS(window->frame_budget_ns - elapsed_ns);
    window->last_swap_ns = SDL_GetTicksNS();
}
