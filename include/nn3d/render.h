#ifndef NN_RENDER_H
#define NN_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/camera.h"
#include "nn3d/hud.h"
#include "nn3d/perf.h"
#include "nn3d/physics.h"
#include "nn3d/shader.h"
#include "nn3d/shadow.h"
#include "nn3d/skybox.h"

enum {
    RENDER_CIRCLE_SEGMENTS = 16,
    RENDER_RINGS = 3,
    RENDER_RING_VERTS = RENDER_CIRCLE_SEGMENTS * 2,
    RENDER_SPHERE_VERTS = RENDER_RINGS * RENDER_RING_VERTS,
    RENDER_MAX_LINE_VERTS = PHYSICS_MAX_BODIES * RENDER_SPHERE_VERTS
};

typedef enum {
    RENDER_OK = 0,
    RENDER_ERR_ARG = -1,
    RENDER_ERR_SHADER = -2,
    RENDER_ERR_GL = -3,
    RENDER_ERR_CAMERA = -4,
    RENDER_ERR_LIMIT = -5
} render_status_t;

/* Every optional effect has an off state. Set env.shadow.strength to zero to skip the
 * shadow pass, set each material's fog_per_m to zero to bypass fog, and leave pass.post
 * NULL to bypass fullscreen processing. A NULL sky uses the clear colour. Leave
 * draw_colliders false to skip debug lines. Leave measure_gpu false to skip timing. */

/* The look of one view. clear_color and line_color are linear RGB in
 * [0, 1]. light_dir is the direction light travels and need not be unit.
 * ambient in [0, 1] is the light a face turned away still receives. */
typedef struct {
    vec3_t clear_color;
    vec3_t fog_color; /* Colour approached by distant fogged surfaces. */
    vec3_t light_dir;
    float ambient;
    vec3_t line_color;
    shadow_cfg_t shadow;
} render_env_t;

/* Caller-owned fullscreen program. The input is the scene colour before the HUD. */
typedef struct {
    shader_t shader;
    int32_t scene_sampler;
} render_post_t;

/* Renderer-owned attachments. Width and height describe the last complete framebuffer. */
typedef struct {
    uint32_t framebuffer;
    uint32_t color;
    uint32_t depth;
    int32_t width_px;
    int32_t height_px;
} render_target_t;

/* One presented view. scene, camera, sky, and physics are borrowed.
 * sky is NULL for a plain clear-colour background. physics is NULL when
 * there is none. draw_colliders adds the body wireframe after the meshes. */
typedef struct {
    const scene_t *scene;
    const camera_t *camera;
    const skybox_t *sky;
    const physics_world_t *physics;
    render_env_t env;
    const render_post_t *post; /* Borrowed. NULL draws directly to the destination. */
    bool draw_colliders;
    int32_t width_px;
    int32_t height_px;
    /* Optional elapsed-time measurement. Leave off if the caller owns an active timer query. */
    bool measure_gpu;
#ifdef NN3D_PIPELINE
    struct pipeline *pipeline;
#endif
} render_pass_t;

typedef vec3_t render_vert_t;

/* Renderer-owned query state. A pending query is never read until GL reports it ready. */
typedef struct {
    uint32_t query;
    uint64_t last_ns;
    bool probed;
    bool pending;
    bool has_result;
} render_timer_t;

/* Shaders and streaming scratch shared by collider lines and HUD triangles.
 * PHYSICS_MAX_BODIES determines its capacity. line_count counts queued collider vertices. */
typedef struct {
    /* Counters cover render_draw, including shadows, post and bind/unbind during target setup.
     * Separate HUD submissions are excluded. GPU time is unavailable until a query completes. */
    perf_render_t stats;
    render_timer_t timer;
    render_target_t post_target;
    shader_t mesh;
    shader_t sky;
    shader_t line;
    uint32_t shadow_depth;
    uint32_t shadow_framebuffer;
    mat4_t shadow_clip;
    int32_t mesh_shadow_clip;
    int32_t mesh_shadow_map;
    int32_t mesh_shadow_strength;
    int32_t mesh_shadow_bias;
    int32_t mesh_mvp;
    int32_t mesh_normal;
    int32_t mesh_light;
    int32_t mesh_tint;
    int32_t mesh_albedo;
    int32_t mesh_ambient;
    int32_t mesh_fog_color;
    int32_t mesh_fog_density;
    int32_t sky_view_proj;
    int32_t sky_sampler;
    int32_t line_mvp;
    int32_t line_color;
    uint32_t line_vao;
    uint32_t line_vbo;
    render_vert_t line_verts[RENDER_MAX_LINE_VERTS];
    size_t line_count;
} renderer_t;

/* Builds the built-in mesh, sky, and line programs. Needs a current GL
 * context. Fails with RENDER_ERR_ARG on NULL.
 * Fails with RENDER_ERR_SHADER when a program fails to build.
 * Fails with RENDER_ERR_GL when the line buffer cannot be created. */
render_status_t render_init(renderer_t *renderer);

/* Builds a fullscreen effect from a game fragment shader without a version line.
 * Sample uniform sampler2D u_scene at in vec2 v_uv and write your own out vec4.
 * The prelude supplies the GLSL version and highp float precision on WebGL. Both
 * pointers are required.
 * Start with unused storage. On success release it with render_post_deinit. */
render_status_t render_post_init(render_post_t *post, const char *fragment);

/* True for a built program. NULL and a released effect return false. */
bool render_post_is_live(const render_post_t *post);

/* Deletes the effect's program. Safe on NULL or a zeroed effect, with its GL context current. */
void render_post_deinit(render_post_t *post);

/* Draws the sky when the pass has one, then visible scene meshes, then
 * optional collider lines. Fails with RENDER_ERR_ARG on a NULL renderer,
 * pass, scene, or camera, or an empty or oversized viewport.
 * Fails with RENDER_ERR_CAMERA when the view cannot be built. Post-processing writes colour
 * only. The destination depth buffer retains its previous contents. Depth testing and
 * back-face culling are enabled on return after the fullscreen draw. */
render_status_t render_draw(renderer_t *renderer, const render_pass_t *pass);

/* Draws an opaque rectangle over a completed scene pass. view describes its drawable. */
render_status_t render_draw_hud_rect(renderer_t *renderer, hud_view_t view, hud_rect_t rect,
                                     vec3_t color);

/* Draws up to HUD_MAX_CHARS letters, digits, spaces, hyphens, points or slashes in logical units.
 * Returns RENDER_ERR_LIMIT if the line exceeds the limit. */
render_status_t render_draw_hud_text(renderer_t *renderer, hud_view_t view, const char *text,
                                     hud_text_style_t style);

/* Draws caller-built HUD triangles in one colour. The batch is borrowed for this call. */
render_status_t render_draw_hud_batch(renderer_t *renderer, hud_view_t view,
                                      const hud_batch_t *batch, vec3_t color);

/* GL renderer name for diagnostics. Borrowed until the current context is destroyed.
 * Call with a current context. Returns an empty string when the name is unavailable. */
const char *render_device_name(void);

/* Reads RGBA pixels, bottom-left origin, width * height * 4 bytes.
 * Fails with RENDER_ERR_ARG on a NULL buffer or an empty viewport. */
render_status_t render_read_rgba(uint8_t *out_pixels, int32_t width_px, int32_t height_px);

/* Deletes programs and the line buffer. Safe on NULL or a zeroed renderer. */
void render_deinit(renderer_t *renderer);

#endif /* NN_RENDER_H */
