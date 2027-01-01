#ifndef NN_TEST_GPU_H
#define NN_TEST_GPU_H

#include "nn3d/game.h"
#include "nn3d/gltf.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d/window.h"

/* The fullscreen output triangle binds and then releases the scene colour texture. */
enum { GPU_OUTPUT_DRAWS = 1, GPU_OUTPUT_TRIANGLES = 1, GPU_OUTPUT_BINDS = 2 };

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
    GPU_STAGE_TIMES = 32,
    GPU_MSAA = 64,
    GPU_FXAA = 128,
    GPU_ANISOTROPY = 256,
    GPU_REMOTE_LIGHT = 512,
    GPU_CASCADES = 1u << 10,
    GPU_CASCADE_TINT = 1u << 11,
    GPU_DEFAULT_TILE = 1u << 12,
    GPU_GGX_GROUND = 1u << 13,
    GPU_PROFILE_FRAMES = 4,
    GPU_OVERLAY_VERTICES = HUD_MAX_CHARS * HUD_GLYPH_VERTICES
};

#define GPU_WHITE_IMAGE "assets/white.ppm"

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

typedef enum {
    GPU_DAY_NOON,
    GPU_DAY_MIDNIGHT,
    GPU_DAY_DRY,
    GPU_DAY_NO_SHADOW,
    GPU_DAY_AMBIENT,
    GPU_DAY_DIM,
    GPU_DAY_DIM_METAL,
    GPU_DAY_LAMP,
    GPU_DAY_OFF /* Use the original shadowed scene for the reference capture. */
} gpu_day_case_t;

typedef enum {
    GPU_TIMER_CHECK_START,
    GPU_TIMER_CHECK_FRESH,
    GPU_TIMER_CHECK_DISCARD,
    GPU_TIMER_CHECK_DONE
} gpu_timer_check_t;

typedef struct {
    uint8_t pixels[GPU_PIXELS][GPU_RGBA]; /* Bottom row first, as read from GL. */
} gpu_frame_t;

typedef struct {
    scene_t scene;
    camera_t camera;
    size_t surface;
    mesh_t mesh;
} gpu_quad_t;

/* Start a caller-owned scene with the borrowed game's camera at the origin.
 * Supply live pointers. A scene setup failure returns GPU_ERR_SCENE. */
gpu_status_t gpu_scene_init(scene_t *scene, camera_t *camera, const game_t *game);

/* Build a white quad at z with half extents (x, y), using the borrowed game's lens.
 * Release quad->mesh with mesh_deinit even after partial initialization. */
gpu_status_t gpu_quad_init(gpu_quad_t *quad, const game_t *game, vec3_t shape);

/* Upload a quad with optional mirrored U or reversed winding for an X reflection.
 * The caller owns the resulting mesh. Invalid dimensions return GPU_ERR_ARG. */
gpu_status_t gpu_quad_upload(mesh_t *out, vec3_t shape, bool mirror_u, bool reverse);

struct game {
    window_t *window;
    renderer_t renderer;
    render_post_t post;
    render_post_t queued_post;
    size_t shader_frames;
    size_t shader_case;
    bool shader_checked;
    scene_t scene;
    camera_t camera;
    mesh_t ridge;
    gltf_asset_t *block;
    gltf_gpu_t *block_gpu;
    mesh_t block_mesh; /* Borrowed from block_gpu for white-texture tests. */
    texture_t white;
    nn_ref_t ground;
    uint32_t cascade_count;
    gpu_frame_t baseline;
    gpu_frame_t candidate;
    perf_t perf;
    uint64_t last_present_ns;
    gpu_timer_check_t timer_check;
    size_t timer_check_frames;
#ifdef NN3D_DRAW_TRACE
    size_t trace_checks;
    bool trace_done;
#endif
    struct gpu_field *field; /* Owns the grass fixture between upload checks. */
    bool field_done;
    vec3_t overlay_vertices[GPU_OVERLAY_VERTICES];
    bool strict;
    bool write_golden;
};

/* Compare an asynchronously linked effect with the original program on live frames.
 * Keeps the borrowed fixture usable while the replacement compiles. */
gpu_status_t gpu_check_post_job(game_t *game);

/* Check selective preparation before the timed frames. */
gpu_status_t gpu_check_prepare(void);

/* Check staged updates and rollback before the timed frames. */
gpu_status_t gpu_check_reload(game_t *game);

/* Builds a fixed view in zeroed caller-owned storage. On failure release partial resources
 * through gpu_fixture_deinit while the window context is still current. */
gpu_status_t gpu_fixture_init(game_t *game);

/* Resolves a bundled asset relative to the executable. Both pointers are required.
 * Returns GPU_ERR_ASSET if the path does not fit the caller's buffer. */
gpu_status_t gpu_asset_path(char *out, size_t capacity, const char *asset);

/* Releases the fixture's resources. Accepts NULL or partially initialized storage. */
void gpu_fixture_deinit(game_t *game);

/* Copy the fixture's shadow settings so other scenes can adjust the coverage radius. */
shadow_cfg_t gpu_copy_shadow(void);

/* Captures the selected effects into caller storage. divisor 1 is the full reference size,
 * 2 exercises a smaller post target. Pixels are tightly packed at the selected resolution. */
gpu_status_t gpu_capture(game_t *game, gpu_frame_t *out, unsigned effects, unsigned divisor);

/* Draw into borrowed frame storage. Reject missing arguments or an oversized pass.
 * Returns GPU_ERR_RENDER on draw, readback or device failure. */
gpu_status_t gpu_read_pass(renderer_t *renderer, gpu_frame_t *out, const render_pass_t *pass);

/* Count actual live objects for a saved multisample target before names can be reused. */
size_t gpu_count_msaa_objects(render_msaa_t target);

/* Draws the same fixed view as gpu_capture, without a synchronous readback. */
gpu_status_t gpu_draw_scene(game_t *game, unsigned effects, unsigned divisor);

/* Check exact image parity and reject an intentionally changed calibration frame. */
gpu_status_t gpu_check_calibration(game_t *game);

/* Advances timer assertions by one callback on the borrowed game fixture.
 * Returns GPU_ERR_RUN if results do not arrive within the callback limit. */
gpu_status_t gpu_check_timer(game_t *game);
#ifdef NN3D_DRAW_TRACE

/* Check submit identity, stream totals, pixels and asynchronous GPU attribution.
 * Advance one callback and set trace_done on success, or return the failed check. */
gpu_status_t gpu_check_trace(game_t *game);
#endif

/* Move the block up-light until scene_update restores its pose.
 * Missing fixture resources return GPU_ERR_SCENE. */
gpu_status_t gpu_raise_block(game_t *game);

/* Measures one real presentation interval and verifies the overlay against framebuffer pixels. */
gpu_status_t gpu_profile_frame(game_t *game);

/* Compare a morph's silhouette before, during and after a change in target weights. */
gpu_status_t gpu_check_morph(game_t *game);

/* Compare rigid and skinned two-joint bars and measure shadow movement. */
gpu_status_t gpu_check_bar(game_t *game);

/* Reuse the bar upload in an animated crowd with staggered phases. */
bool gpu_check_crowd(game_t *game, scene_t *scene, mesh_t mesh);

/* Verify ballistic motion, overlap and opaque depth with the borrowed GPU fixture. */
gpu_status_t gpu_check_particles(game_t *game);

/* Check HDR bloom, automatic bypass, stage ordering and target lifetimes. */
gpu_status_t gpu_check_bloom(game_t *game);

/* Compare Lambert and GGX, exercise generated maps and an authored texture set. */
gpu_status_t gpu_check_material(game_t *game);

/* Check appearance controls on a regular quad and on the same geometry as a prop. */
gpu_status_t gpu_check_appearance(game_t *game);

/* Compare world-locked procedural grain during camera movement and origin shifts. */
gpu_status_t gpu_check_grain(game_t *game);

/* Validate history, disocclusion, scene resizing and full-size output. */
gpu_status_t gpu_check_temporal(game_t *game);

/* Check reflected pixels, reprojection, clip rejection and attachment lifetimes. */
gpu_status_t gpu_check_planar(game_t *game);

/* Check normal mapping on skinned, opaque or blended GGX surfaces sharing one albedo. */
gpu_status_t gpu_check_mapped(game_t *game);

/* Compare rendered PNGs from file and memory and verify bounded memory decoding. */
gpu_status_t gpu_check_texture_memory(game_t *game);

/* Check texture transfer, exposure, tone curves and the forced 8-bit fallback. */
gpu_status_t gpu_check_output(game_t *game);

/* Verify local lighting on a planar receiver and the empty-list path. */
gpu_status_t gpu_check_lights(game_t *game);

/* Render each indirect term, their combination and a return to the original view. */
gpu_status_t gpu_check_indirect(game_t *game);

/* Capture a level view into borrowed storage. Reject a missing fixture or unknown case. */
gpu_status_t gpu_day_capture(game_t *game, gpu_frame_t *out, gpu_day_case_t which);

/* Checks a fogged horizon, a shadowless night and hemisphere lighting. */
gpu_status_t gpu_check_day(game_t *game);

/* Measure the Rec. 709 luma of a borrowed RGBA pixel in display code values. */
float gpu_measure_luma(const uint8_t pixel[GPU_RGBA]);

/* Runs A/B, shadow receiver, post bypass and repeatability checks. Both frames are scratch. */
gpu_status_t gpu_check_switches(game_t *game);

/* Verifies albedo binding counts, compositing, depth rejection and shared caster LOD. */
gpu_status_t gpu_check_queue(game_t *game);

/* Compare a full draw against the same frame with the optional depth pyramid. */
gpu_status_t gpu_check_depth(game_t *game);

#ifndef __EMSCRIPTEN__
/* Check worker ownership, cancellation and admission on the current GL context. */
gpu_status_t gpu_check_stream(void);
#endif

/* Check grass and advance the upload test by one host frame until field_done.
 * Return GPU_ERR_RUN if no completed slot can be reused within the frame limit. */
gpu_status_t gpu_check_field(game_t *game);

/* Release a partial grass check before the fixture's GL context is destroyed. */
void gpu_field_deinit(game_t *game);

/* Check a single quad in opaque and grass batches using the fixture's scratch frames. */
gpu_status_t gpu_check_instances(game_t *game);

/* Compare a packed drawable and ordinary meshes in the instance fixture's empty view. */
gpu_status_t gpu_check_tints(game_t *game, scene_t *scene, render_pass_t pass);

/* Compares the shadowed, fogged view with the opaque RGB llvmpipe reference, or records a
 * replacement when requested. A reference I/O or capture failure is fatal on every driver. */
gpu_status_t gpu_check_golden(game_t *game);

#endif /* NN_TEST_GPU_H */
