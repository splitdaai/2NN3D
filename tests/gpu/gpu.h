#ifndef NN_TEST_GPU_H
#define NN_TEST_GPU_H

#include "nn3d/game.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d/window.h"

enum {
    GPU_WIDTH = 320,
    GPU_HEIGHT = 180,
    GPU_PIXELS = GPU_WIDTH * GPU_HEIGHT,
    GPU_RGB = 3,
    GPU_RGBA = 4,
    GPU_HALF_SIZE_DIVISOR = 2,
    GPU_OFF = 0,
    GPU_SHADOW = 1,
    GPU_FOG = 2,
    GPU_POST = 4,
    GPU_TIMER = 8,
    GPU_FILTER = 16,
    GPU_PROFILE_FRAMES = 4,
    GPU_OVERLAY_VERTICES = HUD_MAX_CHARS * HUD_GLYPH_VERTICES
};

typedef enum {
    GPU_OK = 0,
    GPU_ERR_ARG,
    GPU_ERR_ALLOC,
    GPU_ERR_WINDOW,
    GPU_ERR_ASSET,
    GPU_ERR_SCENE,
    GPU_ERR_RENDER,
    GPU_ERR_FILE,
    GPU_ERR_PICTURE,
    GPU_ERR_RUN
} gpu_status_t;

typedef struct {
    uint8_t pixels[GPU_PIXELS][GPU_RGBA]; /* Bottom row first, as read from GL. */
} gpu_frame_t;

struct game {
    window_t *window;
    renderer_t renderer;
    render_post_t post;
    scene_t scene;
    camera_t camera;
    mesh_t ridge;
    mesh_t block;
    texture_t white;
    nn_ref_t ground;
    gpu_frame_t baseline;
    gpu_frame_t candidate;
    perf_t perf;
    uint64_t last_present_ns;
    vec3_t overlay_vertices[GPU_OVERLAY_VERTICES];
    bool strict;
    bool write_golden;
};

/* Builds a fixed view in zeroed caller-owned storage. On failure release partial resources
 * through gpu_fixture_deinit while the window context is still current. */
gpu_status_t gpu_fixture_init(game_t *game);

/* Resolves a bundled asset relative to the executable. Both pointers are required.
 * Returns GPU_ERR_ASSET if the path does not fit the caller's buffer. */
gpu_status_t gpu_asset_path(char *out, size_t capacity, const char *asset);

/* Releases the fixture's resources. Accepts NULL or partially initialized storage. */
void gpu_fixture_deinit(game_t *game);

/* Captures the selected effects into caller storage. divisor 1 is the full reference size,
 * 2 exercises a smaller post target. Pixels are tightly packed at the selected resolution. */
gpu_status_t gpu_capture(game_t *game, gpu_frame_t *out, unsigned effects, unsigned divisor);

/* Draws the same fixed view as gpu_capture, without a synchronous readback. */
gpu_status_t gpu_draw_scene(game_t *game, unsigned effects, unsigned divisor);

/* Measures one real presentation interval and verifies the overlay against framebuffer pixels. */
gpu_status_t gpu_profile_frame(game_t *game);

/* Runs A/B, shadow receiver, post bypass and repeatability checks. Both frames are scratch. */
gpu_status_t gpu_check_switches(game_t *game);

/* Compares the shadowed, fogged view with the opaque RGB llvmpipe reference, or records a
 * replacement when requested. A reference I/O or capture failure is fatal on every driver. */
gpu_status_t gpu_check_golden(game_t *game);

#endif /* NN_TEST_GPU_H */
