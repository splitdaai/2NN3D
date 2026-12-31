#ifndef NN_RENDER_H
#define NN_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/calibration.h"
#include "nn3d/camera.h"
#include "nn3d/daylight.h"
#include "nn3d/depth.h"
#include "nn3d/draw_queue.h"
#include "nn3d/hud.h"
#include "nn3d/indirect.h"
#include "nn3d/inspector.h"
#include "nn3d/light.h"
#include "nn3d/perf.h"
#include "nn3d/physics.h"
#include "nn3d/planar.h"
#include "nn3d/quality.h"
#include "nn3d/render_samples.h"
#ifdef NN3D_DRAW_TRACE
#include "nn3d/render_trace.h"
#endif
#include "nn3d/scatter.h"
#include "nn3d/shader.h"
#include "nn3d/shadow.h"
#include "nn3d/skybox.h"

enum {
    RENDER_UPLOAD_SLOTS = 3,
    RENDER_MSAA_OBJECTS = 3, /* One framebuffer plus colour and depth renderbuffers. */
    RENDER_BLOOM_LEVELS = 5,
    RENDER_BLOOM_STAGES = 2 * RENDER_BLOOM_LEVELS,
    RENDER_GAME_STAGES = 4,
    /* One additional display image when FXAA precedes a game stage. */
    RENDER_POOL_TARGETS = RENDER_BLOOM_STAGES + RENDER_GAME_STAGES + 1,
    RENDER_CIRCLE_SEGMENTS = 16,
    RENDER_RINGS = 3,
    RENDER_RING_VERTS = RENDER_CIRCLE_SEGMENTS * 2,
    RENDER_SPHERE_VERTS = RENDER_RINGS * RENDER_RING_VERTS,
    RENDER_MAX_LINE_VERTS = PHYSICS_MAX_BODIES * RENDER_SPHERE_VERTS
};

typedef enum {
    RENDER_OK = 0,
    RENDER_PENDING = 1,
    RENDER_ERR_ARG = -1,
    RENDER_ERR_SHADER = -2,
    RENDER_ERR_GL = -3,
    RENDER_ERR_CAMERA = -4,
    RENDER_ERR_LIMIT = -5
} render_status_t;

/* Every optional effect has an off state. Set env.shadow.strength to zero to skip the
 * shadow pass, set each material's fog_per_m to zero to bypass fog, and leave pass.post
 * NULL with zero stage_count to bypass game effects. A NULL sky uses the clear colour. Leave
 * draw_colliders false to skip debug lines. Leave both measurement switches off for no timing. */

typedef enum {
    RENDER_TONE_ACES,
    RENDER_TONE_AGX,
    RENDER_TONE_NONE
} render_tone_t;

/* Scene colours are linear RGB. light_dir points along the incoming sunlight.
 * Use independent nonnegative sun, ambient and sky intensities in relative units.
 * Sun RGB and its product with intensity must be finite and nonnegative.
 * Values above one are allowed. Exposure is a linear multiplier, 1 for neutral, 0 for black.
 * The renderer applies exposure, the selected curve (ACES by default), sRGB encoding
 * and sub-step dither before any game post shader. Draw the HUD last, using sRGB colours. */
typedef struct {
    vec3_t clear_color;
    vec3_t fog_color; /* Colour approached by distant fogged surfaces. */
    vec3_t light_dir;
    vec3_t sun_color;
    float sun_intensity;
    float ambient;
    float sky_intensity;
    float exposure;
    float bloom_strength; /* [0, 1] mix before exposure. Zero or an RGBA8 scene bypasses bloom. */
    render_tone_t tone;
    vec3_t line_color;
    shadow_cfg_t shadow;
    vec3_t sky_ambient; /* Flat GGX specular radiance without daylight. Black disables it. */
    float reflection_strength; /* [0, 1], blend in a borrowed reflection or lighting probe. */
    /* XZ direction, peak displacement in local metres for a one-metre blade, and
     * caller-controlled phase time. A zero direction or strength disables wind. */
    vec3_t wind_dir;
    float wind_strength_m;
    float wind_time_s;
} render_env_t;

/* Owns a pending upload or a finished scene assembly. Keep live owners in place. */
typedef struct {
    mesh_t mesh;
    uint32_t tints;
    size_t capacity;
    size_t vertices;
    size_t indices;
} render_parts_t;

/* Caller-owned GPU copy of one batch's instance records. A normal resident borrows the
 * mesh. Mesh and parts uploads own their buffers, including optional alternate indices.
 * Do not copy live owners or modify their fields. */
typedef struct {
    mesh_t mesh;
    size_t count;
    size_t first;
    uint32_t vao;
    uint32_t vbo;
    uint32_t part_tints;
    uint32_t face_ebo;
    bool owns_mesh;
    bool faceted;
    bool using_faces;
} render_resident_t;

/* Caller-owned instance snapshot. Keep the fields read-only, do not copy live handles.
 * submitted_bytes includes initial transforms and colours, then explicit RGB writes only. */
typedef struct {
    uint32_t vao;
    uint32_t poses;
    uint32_t colors;
    size_t count;
    size_t first;
    bool using_faces;
    uint64_t submitted_bytes;
} render_tints_t;

/* Borrowed for render_draw only. Cells must be nonempty ascending disjoint spans.
 * Supply a mesh_upload mesh, one opaque or cutout material and positive scales.
 * Choose instances for per-draw streaming, resident for interleaved GPU data or tints
 * for fixed transforms. A matching non-assembly resident can also supply the mesh and
 * optional face indices for tints. Its interleaved instance data is ignored in this case.
 * Advance the planar surface revision when replacing data, including reused GL names.
 * Material and instance tints are linear RGB. Albedo textures use TEXTURE_SRGB.
 * Instances receive shadows without casting. Grass enables wind, two-sided rendering
 * and wrapped lighting. Zero distance disables shrinking and the distance gate. */
typedef struct {
    mesh_t mesh;
    texture_t texture;
    scene_material_t material;
    const instance_t *instances;
    size_t count;
    const instance_cell_t *cells;
    size_t cell_count;
    float max_distance_m;
    bool grass;
    render_resident_t *resident;
    render_tints_t *tints;
    bool rotate_uploads; /* Reuse completed streaming buffers before replacing storage. */
} render_batch_t;

/* Caller-owned fullscreen program. The input is display-space sRGB before the HUD. */
typedef struct {
    shader_t shader;
    int32_t scene_sampler;
    int32_t resolution;
    int32_t time;
    int32_t stage_sampler;
    shader_job_t pending; /* Never owns a program at the same time as shader. */
} render_post_t;

/* Each stage samples the previous result or the original display-space scene. Divide the
 * viewport dimensions by divisor, rounding up. The final stage must be full resolution.
 * The optional pass.post shorthand appends one full-size stage reading the previous result.
 * For a two-input program, secondary names an earlier stage (one-based) sampled as u_stage.
 * Leave secondary zero for single-input programs. Unreachable stages are validated but skipped. */
typedef enum {
    RENDER_PREVIOUS,
    RENDER_DISPLAY
} render_input_t;
typedef struct {
    const render_post_t *program;
    render_input_t input;
    uint8_t divisor;
    uint8_t secondary;
} render_stage_t;

/* Renderer-owned attachments. Width and height describe the last complete framebuffer. */
typedef struct {
    uint32_t framebuffer;
    uint32_t color;
    uint32_t depth;
    bool depth_texture; /* Otherwise a renderbuffer. */
    bool floating;
    int32_t width_px;
    int32_t height_px;
} render_target_t;

/* Program-local bindings for the camera and optional rigid-motion resolves. */
typedef struct {
    int32_t depth;
    int32_t past;
    int32_t transform;
    int32_t clip;
    int32_t reuse;
    int32_t velocity;
} render_temporal_inputs_t;

/* A single temporal view per renderer. The alternating HDR or RGBA8 targets never
 * alias each other. Alpha stores logarithmic depth for history rejection. */
enum { RENDER_HISTORY_TARGETS = 2 };
typedef struct {
    render_post_t resolve;
    render_target_t history[RENDER_HISTORY_TARGETS];
    mat4_t previous;
    mat4_t projection;
    mat4_t reproject;
    nn_ref_t camera;
    render_temporal_inputs_t inputs;
    struct render_motion *motion; /* Owned only after requesting object vectors. */
    int32_t width_px;
    int32_t height_px;
    unsigned phase;
    unsigned samples; /* Valid samples since a cut, capped at the supersampling period. */
    bool supersample;
    bool valid;
    bool used;
} render_temporal_t;

/* Mesh and shadow submissions share one palette across all detail levels. */
typedef draw_skin_t render_skin_t;

/* Cached multisample storage follows the size and format of scene_target.
 * requested != 0 with framebuffer == 0 caches an unsupported count.
 * actual is nonzero only while all three names are live. Only colour resolves. */
typedef struct {
    uint32_t framebuffer;
    uint32_t color;
    uint32_t depth;
    bool floating;
    int32_t width_px;
    int32_t height_px;
    int32_t requested;
    int32_t actual;
} render_msaa_t;

/* Created on demand with crowd_create in nn3d/crowd.h. */
typedef struct crowd crowd_t;
typedef struct particle_gpu particle_gpu_t;

/* One presented view. scene, camera, sky, and physics are borrowed.
 * sky is NULL for a plain clear-colour background. physics is NULL when
 * there is none. draw_colliders adds the body wireframe after the meshes. */
typedef struct {
    const scene_t *scene;
    const camera_t *camera;
    const skybox_t *sky;
    /* Optional specular cubemap. A skybox prepared with skybox_prepare_lighting
     * also supplies diffuse irradiance for GGX. Both follow sky_intensity.
     * The probe may differ from the visible sky. */
    const skybox_t *reflection_probe;
    const physics_world_t *physics;
    render_env_t env;
    const render_stage_t *stages; /* Borrowed in array order after bloom and display output. */
    size_t stage_count; /* Zero to RENDER_GAME_STAGES inclusive. */
    float time_s;
    const render_post_t *post; /* Borrowed final stage, independent of the stage array. */
    bool force_rgba8; /* Exercise the linear 8-bit fallback even on a float-capable device. */
    bool draw_colliders;
    int32_t width_px;
    int32_t height_px;
    /* Optional elapsed-time measurement. Leave off if the caller owns an active timer query. */
    bool measure_gpu;
    bool measure_stages; /* Measure post groups instead of the whole draw. Queries never nest. */
    uint8_t samples; /* Scene MSAA, 0 (off), 2 or 4. Subject to device and format support. */
    bool fxaa; /* Filter the display input to all game stages, before grain and the HUD. */
    /* Borrowed. Replaces the clear sky or cubemap, sun and fog colour. Its hemisphere
     * replaces both env.ambient and env.sky_ambient. Set env.sky_intensity to one for
     * neutral sky and hemisphere lighting. */
    const daylight_t *daylight;
    /* Borrowed for render_draw. Zero count bypasses all local lighting.
     * With appearance.lighting.light_props, non-grass batches select lights per cell.
     * Otherwise instanced batches receive sun, sky and fog only. */
    light_list_t local_lights;
    const render_batch_t *batches;
    size_t batch_count;
    /* Borrowed for this draw. Each node may appear at most once. Omit a palette
     * to draw the mesh in bind pose. */
    const render_skin_t *skins;
    size_t skin_count;
    /* Borrowed diffuse and GGX controls for ordinary meshes. NULL disables all three. */
    const indirect_t *indirect;
    /* Optional borrowed settings for this view. NULL uses appearance_default().
     * Grass always keeps its own wrapped lighting and ignores surface controls. */
    const appearance_t *appearance;
    /* Optional flat mirror. NULL or zero strength restores ordinary material shading. */
    const planar_surface_t *planar;
    /* Optional borrowed front face for conservative main-camera occlusion.
     * Reflections, temporal passes and reduced scene resolutions skip culling by this face. */
    const draw_occluder_t *occluder;
    /* 0 or 100 draws at full size. 50..99 scales the scene, preserving the output
     * dimensions, camera aspect, HUD and post stages. Never changes by itself. */
    uint8_t scene_percent;
    /* Reproject the prior view before tone mapping. Use with single-sample depth.
     * Request a fresh unjittered frame on teleports, cuts or unrelated scene changes. */
    bool temporal;
    bool reset_history;
    /* Borrowed, opaque animated instance groups. Their meshes receive shadows. */
    crowd_t *const *crowds;
    size_t crowd_count;
    /* Opt in to screen velocities for opaque rigid nodes. Requires temporal. */
    bool motion_vectors;
    /* Optional additive jets from nn3d/particle_gpu.h, borrowed for the main view only. */
    const particle_gpu_t *particles;
    /* Optional borrowed scratch for opaque occlusion. Only the main colour pass uses it. */
    depth_pyramid_t *depth_pyramid;
    /* Reuse expired stage colours. Every effect must write every output pixel. */
    bool reuse_stage_targets;
    /* Opt into per-fragment point and spot selection for up to LIGHT_CLUSTER_MAX emitters.
     * Larger lists retain the default nearest LIGHTS_PER_DRAW selection. */
    bool clustered_lights;
    /* Use sixteen subpixel phases with longer accumulation on still pixels. Requires temporal. */
    bool supersample;
    /* Optional reusable main-view commands. Temporal jitter, occlusion, skins and
     * detail selection bypass recording. Borrowed for this draw only. */
    draw_commands_t *commands;
    /* Select one fixed material program when the visible queue is homogeneous. */
    bool specialize_materials;
    /* Trace the visible planar receiver against this view's opaque colour and depth.
     * Misses fall back to the saved plane, then the reflection probe or sky ambient. */
    bool hybrid_reflections;
} render_pass_t;

/* A single renderer-owned capture. Its draw history is independent of the main view. */
typedef struct {
    draw_queue_t queue;
    render_target_t target;
    render_target_t snapshot; /* Separate colour and depth for screen-space rays. */
    planar_view_t captured;
    mat4_t clip;
    uint64_t captures;
    bool collected; /* The current draw used this view, even on a capture cache hit. */
} render_planar_t;

/* Private uniform locations for one program that samples the shadow atlas. */
typedef struct {
    int32_t clip;
    int32_t map;
    int32_t strength;
    int32_t bias;
    int32_t filtered;
    int32_t splits;
    int32_t layers;
    int32_t transform;
    int32_t debug;
} render_receiver_t;

/* Uniforms shared by the procedural sky and its horizon fog. */
typedef struct {
    int32_t rays;
    int32_t zenith;
    int32_t horizon;
    int32_t optical_depth;
    int32_t sky_gain;
} render_day_uniforms_t;

/* Private surface lighting locations shared by mesh and instance receivers. */
typedef struct {
    render_day_uniforms_t sky;
    int32_t day;
    int32_t eye;
    int32_t ground;
    int32_t falloff;
    int32_t light;
    int32_t sun;
    int32_t ambient;
    int32_t fog_color;
    int32_t clip_plane;
} render_lighting_t;

/* Each mesh program has its own uniform locations. */
typedef struct {
    shader_t shader;
    int32_t mvp;
    int32_t normal;
    int32_t tint;
    int32_t albedo;
    int32_t fog_density;
    int32_t model;
    int32_t local;
    int32_t local_count;
    int32_t forward_map;
    int32_t forward_scale;
    render_receiver_t shadow;
    render_lighting_t lighting;
    int32_t sky_ambient;
    int32_t reflection_probe;
    int32_t reflection_strength;
    int32_t reflection_intensity;
    int32_t ibl_level;
    int32_t ibl_response;
    int32_t planar_map;
    int32_t planar_clip;
    int32_t planar_strength;
    int32_t indirect;
    int32_t indirect_grid;
    int32_t indirect_field;
    int32_t indirect_spheres;
    int32_t occlusion_strength;
    int32_t cutoff;
    int32_t opacity;
    int32_t response;
    int32_t grain;
    int32_t weights;
    int32_t water;
    int32_t phase;
    int32_t ggx;
    int32_t metallic;
    int32_t finish;
    int32_t emissive;
    int32_t emissive_map;
    int32_t has_emissive;
    int32_t normal_map;
    int32_t has_normal;
    int32_t normal_scale;
    int32_t packed_map;
    int32_t has_packed;
    int32_t skinned;
    int32_t skin;
} render_mesh_program_t;

/* Renderer-owned. A failed first link leaves the slot empty until the next render_init. */
typedef struct {
    render_mesh_program_t mesh;
    bool attempted;
} render_variant_t;

/* Uniform locations belong to one linked program. */
typedef struct {
    shader_t shader;
    int32_t view_proj;
    int32_t wind;
    int32_t time;
    int32_t distance;
    int32_t grass;
    int32_t albedo;
    int32_t tint;
    int32_t cutoff;
    int32_t coverage;
    int32_t fog_density;
    render_receiver_t shadow;
    render_lighting_t lighting;
} render_instance_program_t;

/* Inputs retained by the dedicated white-albedo program across views.
 * Its only other varying uniform is the view-projection matrix. */
typedef struct {
    vec3_t light_dir;
    vec3_t sun;
    vec3_t fog;
    vec3_t tint;
    vec3_t eye;
    float ambient;
    float distance_m;
    float fog_per_m;
} render_plain_inputs_t;

/* Private to the renderer. A non-null fence protects a submitted buffer from reuse. */
typedef struct {
    uint32_t vbo;
    size_t capacity_bytes;
    void *fence;
} render_upload_slot_t;

/* Probe each slot at most once per view. A sync failure disables rotation until teardown. */
typedef struct {
    render_upload_slot_t slots[RENDER_UPLOAD_SLOTS];
    size_t cursor;
    bool disabled;
    bool alternate_bound;
} render_upload_pool_t;

/* Private to the renderer. A dedicated VAO leaves all borrowed mesh VAOs unchanged. */
typedef struct {
    uint32_t vao;
    uint32_t vbo;
    render_instance_program_t general;
    render_instance_program_t solid;
    render_instance_program_t plain;
    render_instance_program_t faces;
    bool tried_faces;
    bool tried_solid;
    bool tried_plain;
    uint32_t cached_program;
    render_plain_inputs_t plain_inputs;
    render_mesh_program_t props; /* Built on first request for full prop lighting. */
    int32_t prop_view_proj;
    int32_t prop_distance;
    int32_t prop_coverage;
    render_upload_pool_t uploads;
} render_instances_t;

typedef vec3_t render_vert_t;

/* Renderer-owned query state. A pending query is never read until GL reports it ready. */
typedef struct {
    uint32_t query;
    uint64_t last_ns;
    bool probed;
    bool pending;
    bool has_result;
    bool discard_pending; /* This interval crossed a gap in scene timing. */
} render_timer_t;

/* Private depth inputs from the last shadow pass. Keep exact values, never borrowed
 * pointers. Skins and rows refresh tiles touched by their posed bounds. */
typedef struct {
    mat4_t model;
    uint64_t generation;
    uint32_t vao;
    int32_t index_count;
    uint32_t cutout;
    float cutoff;
    float radius_m;
    bool skinned;
    bool repeated;
    bool live;
    bool phase; /* Matches history.phase when submitted this frame. */
} render_shadow_caster_t;

/* Half-open texel coordinates relative to the bottom left of one atlas tile. */
typedef struct {
    int32_t left;
    int32_t bottom;
    int32_t right;
    int32_t top;
} render_shadow_region_t;

typedef struct {
    /* Stable scene slots keep draw sorting and removals from shifting every key. */
    render_shadow_caster_t casters[SCENE_MAX_NODES];
    /* Only bits in region_mask have a live subregion for the current update. */
    render_shadow_region_t regions[SHADOW_MAX_CASCADES];
    uint32_t region_mask;
    mat4_t clips[SHADOW_MAX_CASCADES];
    size_t count;
    uint64_t revision;
    uint32_t cascades;
    uint32_t tile_px;
    bool phase; /* Flip each frame to retire missing slots only after a removal. */
} render_shadow_history_t;

/* Shaders and streaming scratch shared by collider lines and HUD triangles.
 * PHYSICS_MAX_BODIES determines its capacity. line_count counts queued collider vertices. */
typedef struct {
    /* Counters cover render_draw, including shadows, post and bind/unbind during target setup.
     * Separate HUD submissions are excluded. GPU time is unavailable until a query completes. */
    perf_render_t stats;
    render_timer_t timer;
#ifdef NN3D_DRAW_TRACE
    render_trace_t trace;
    render_timer_t trace_timer;
#endif
    render_timer_t stage_timers[PERF_POST_GROUPS];
    render_target_t pool[RENDER_POOL_TARGETS];
    size_t pool_used; /* Physical slots in this draw, excluding post_target. */
    size_t stage_slots[RENDER_GAME_STAGES]; /* Zero names post_target, then slots after bloom. */
    size_t target_objects; /* Live framebuffer, texture and depth names for scene and stages. */
    render_post_t downsample;
    render_post_t upsample;
    int32_t first_level;
    int32_t detail_sampler;
    int32_t blend_weight;
    int32_t max_samples; /* Device limit. Some formats support fewer counts. */
    int32_t scene_samples; /* Active draw sample count. Zero when bypassed. */
    render_msaa_t msaa;
    render_post_t fxaa;
    draw_queue_t queue;
    size_t request_slots; /* Valid history span of this frame's scene. */
    render_planar_t planar;
    render_instances_t instances;
    render_target_t scene_target;
    render_temporal_t temporal;
    render_target_t post_target;
    render_post_t output;
    int32_t output_exposure;
    int32_t output_tone;
    int32_t output_image;
    bool float_supported;
    bool fallback_logged;
    render_mesh_program_t mesh; /* Opaque meshes without a clip plane. */
    render_mesh_program_t masked_mesh; /* Cutouts, blending or a planar capture. */
    render_mesh_program_t lit_mesh;
    render_variant_t lambert;
    render_variant_t scalar_ggx;
    uint32_t mesh_program; /* Program selected for the main scene queue on the last draw. */
    render_mesh_program_t hybrid_mesh;
    int32_t screen_color;
    int32_t screen_depth;
    int32_t screen_clip;
    int32_t depth_terms;
    int32_t plane_normal;
    light_clusters_t light_clusters;
    struct render_forward *forward; /* Optional per-view light atlas. */
    shader_t cutout_shadow;
    int32_t cutout_mvp;
    int32_t cutout_clamp_near;
    int32_t cutout_skinned;
    int32_t cutout_skin;
    int32_t cutout_albedo;
    int32_t cutout_threshold;
    shader_t sky;
    texture_t reflection_fallback;
    shader_t day;
    render_day_uniforms_t day_sky;
    int32_t day_sun;
    int32_t day_light;
    shader_t line;
    size_t max_skin_joints; /* Derived from the vertex uniform budget at startup. */
    int32_t line_skinned;
    int32_t line_skin;
    uint32_t shadow_depth;
    uint32_t shadow_framebuffer;
    mat4_t shadow_clip;
    shadow_fit_t shadow_fit;
    render_shadow_history_t shadow_history;
    int32_t shadow_atlas_px;
    int32_t shadow_tile_px;
    int32_t sky_intensity;
    int32_t sky_view_proj;
    int32_t sky_sampler;
    int32_t line_mvp;
    int32_t line_clamp_near;
    int32_t line_color;
    uint32_t line_vao;
    uint32_t line_vbo;
    size_t line_capacity_bytes;
    calibration_path_t submission;
    bool submission_used;
    render_vert_t line_verts[RENDER_MAX_LINE_VERTS];
    size_t line_count;
} renderer_t;

#ifndef NN3D_NO_INSTANCES
/* Copy count nonempty, finite instances with positive scales into separate transform
 * and colour buffers. Start with a zeroed handle. Needs a current GL context.
 * Bad inputs return RENDER_ERR_ARG, oversized requests or insufficient staging memory
 * return RENDER_ERR_LIMIT and GPU setup failures return RENDER_ERR_GL. */
render_status_t render_tints_init(render_tints_t *tints, const instance_t *items, size_t count);

/* Submit a nonempty span of finite, linear RGB triples between draws. Return RENDER_ERR_ARG
 * for an invalid handle, range or colour without writing any of the span. */
render_status_t render_tints_update(render_tints_t *tints, size_t first, const vec3_t *rgb,
                                    size_t count);

/* Release the snapshot with its GL context current. Safe on NULL or a zeroed handle. */
void render_tints_deinit(render_tints_t *tints);
#endif

/* Upload a nonempty streaming batch once with its GL context current. Start with zeroed
 * storage. The CPU instances can be released on success. Keep the mesh live until deinit.
 * Fails with RENDER_ERR_ARG for NULL, live storage or an invalid source, RENDER_ERR_LIMIT
 * for oversized data, or RENDER_ERR_GL on device failure. */
render_status_t render_resident_init(render_resident_t *resident, const render_batch_t *batch);

/* Upload a CPU mesh and instance records into a zeroed owner. Use out->mesh and
 * out as the resident of a batch with the same count. Inputs are borrowed only during
 * upload. Small repeated meshes with constant normals per triangle can share positions
 * on the simple WebGL path. Textures and smooth normals keep the original indices.
 * Release with render_resident_deinit. Returns RENDER_ERR_ARG for invalid spans or
 * indices, RENDER_ERR_LIMIT for excessive counts, RENDER_ERR_GL on device failure. */
render_status_t render_resident_init_mesh(render_resident_t *out, const mesh_cpu_t *source,
                                         const instance_t *items, size_t count);

/* Reserve a zeroed builder for exact vertex and index totals. Append in triangle order.
 * All parts share local space, visibility, material, light selection and motion. A mesh is
 * borrowed only during append. Tints are finite, non-negative linear RGB.
 * Return RENDER_ERR_ARG for invalid data, RENDER_ERR_LIMIT for capacity or allocation
 * failure and RENDER_ERR_GL for device failure. */
render_status_t render_parts_init(render_parts_t *parts, size_t vertices, size_t indices);
render_status_t render_parts_append(render_parts_t *parts, const mesh_cpu_t *mesh, vec3_t tint);

/* Borrow a completed assembly as one scene drawable. Pass a zeroed output to receive a
 * non-owning mesh_t. The per-part colours multiply the material tint. Use white to keep
 * the original colours. Keep parts alive until every scene reference is gone, then call
 * render_parts_deinit. An assembly used this way cannot be transferred to a resident.
 * Returns RENDER_ERR_ARG for an incomplete assembly or live output and RENDER_ERR_GL
 * on device failure. The output remains unchanged on error. */
render_status_t render_parts_drawable(render_parts_t *parts, mesh_t *out);

/* Transfer a complete assembly to a zeroed resident. Use resident->mesh, one instance,
 * unit scale and white root tint. Move and rotate with render_resident_update. Release
 * with render_resident_deinit. Failed finishes leave the builder owned by the caller. */
render_status_t render_parts_finish(render_parts_t *parts, render_resident_t *resident,
                                    const instance_t *root);

/* Release a scene assembly or an unfinished upload. Safe after a resident transfer. */
void render_parts_deinit(render_parts_t *parts);

/* Submit a contiguous replacement between draws with the original GL context current.
 * first and count are measured in instance records. Items are borrowed for this
 * call only. Keep cell bounds conservative after movement and advance any planar surface
 * revision. RENDER_ERR_ARG means NULL, a released owner, an empty or out-of-bounds range,
 * or an invalid root for an assembly.
 * RENDER_OK reports submission without waiting for the GPU. */
render_status_t render_resident_update(render_resident_t *resident, size_t first,
                                        const instance_t *items, size_t count);

/* Release the GPU copy in its original context. Safe on NULL or a zeroed owner. */
void render_resident_deinit(render_resident_t *resident);

/* Builds the mesh, line and output programs. Needs a current GL
 * context. Fails with RENDER_ERR_ARG on NULL.
 * Fails with RENDER_ERR_LIMIT if the local lights exceed the fragment uniform budget.
 * Fails with RENDER_ERR_LIMIT when the vertex uniform budget cannot fit one joint.
 * Fails with RENDER_ERR_SHADER when a program fails to build.
 * Fails with RENDER_ERR_GL when required GPU resources cannot be created. */
render_status_t render_init(renderer_t *renderer);

/* Optionally compile a view's remaining programs before entering gameplay. Supply an
 * initialized renderer and a pass with just the desired sky, daylight, local light count,
 * batch count, appearance, shadow strength, temporal, FXAA, bloom and specialize_materials
 * settings. A non-null planar with hybrid_reflections set selects the hybrid receiver.
 * No scene, targets, lights, batches or plane data are read. A non-null daylight supersedes
 * a sky. Repeated calls reuse linked programs. With no local lights, prepare both opaque
 * and masked mesh programs. With specialize_materials, try both fixed programs. A failed
 * variant falls back to the usual program without failing preparation.
 * Temporal with MSAA, motion_vectors or supersample without temporal, and instance requests
 * in a build without instance support return RENDER_ERR_ARG. Prior links remain available on
 * failure. Requires GL. */
render_status_t render_prepare(renderer_t *renderer, const render_pass_t *pass);

/* A frozen frame at the current drawable size. Draw the same scene and overlays
 * into the default framebuffer on each call, without swapping or stepping the game.
 * Return false to abort. All data is borrowed only for render_calibrate. */
typedef struct {
    int32_t width_px;
    int32_t height_px;
    bool (*draw)(void *context);
    void *context;
} render_calibration_t;

/* Optional loading-time test, before presentation or starting timer queries.
 * Replays up to CALIBRATION_FRAMES, replacing the back buffer and draw statistics.
 * Installs and returns the winning submission path until deinit or recalibration.
 * Invalid inputs, errors, over-budget runs or mismatched pixels restore the default.
 * Supply an initialized renderer, a frozen frame and writable report. Redraw before swap. */
calibration_path_t render_calibrate(renderer_t *renderer, const render_calibration_t *frame,
                                    calibration_report_t *report);

/* Builds a fullscreen effect from a game fragment shader without a version line.
 * Sample display-space uniform sampler2D u_scene at in vec2 v_uv and write an out vec4.
 * Optional uniform vec2 u_resolution is the output size in pixels. uniform float u_time
 * is pass.time_s in seconds. textureSize(u_scene, 0) gives the source dimensions.
 * The prelude supplies the GLSL version and highp float precision on WebGL. Both
 * pointers are required.
 * Start with unused storage. On success release it with render_post_deinit. */
render_status_t render_post_init(render_post_t *post, const char *fragment);

/* Submit the same effect into a zeroed post. Discard the fragment source on return.
 * Reject NULL arguments or a busy post. Call render_post_deinit to cancel or release. */
render_status_t render_post_submit(render_post_t *post, const char *fragment);

/* Poll the submitted effect once per frame. Returns RENDER_PENDING until completion,
 * RENDER_OK for a usable effect or RENDER_ERR_SHADER on compile/link failure.
 * Requires the submitting context. Without parallel support the first poll may block. */
render_status_t render_post_poll(render_post_t *post);

/* True for a built program. NULL and a released effect return false. */
bool render_post_is_live(const render_post_t *post);

/* Deletes the effect's program. Safe on NULL or a zeroed effect, with its GL context current. */
void render_post_deinit(render_post_t *post);

/* Draws the sky, opaque and cutout meshes by state, blended meshes back to front,
 * then optional collider lines. Blending depth-tests without writing depth. The pass
 * restores depth writes and disables blending. Fails with RENDER_ERR_ARG on a NULL renderer,
 * pass, scene, or camera, an empty or oversized viewport, an unsupported sample request,
 * invalid scale, temporal with MSAA, motion_vectors or supersample without temporal,
 * invalid appearance, lighting or exposure, an unknown tone curve, or bloom outside [0, 1],
 * nonfinite time, an invalid stage list, an uninitialized game post effect, a borrowed
 * detail table with an invalid level count or finest level, or a nonempty light list
 * with a missing array or invalid entries, or invalid indirect lighting.
 * Scaled sunlight and all three scaled sky colours must fit in floating-point RGB.
 * Stale or duplicate skin references and palettes incompatible with any detail level
 * also return RENDER_ERR_ARG. RENDER_ERR_LIMIT means too many skin joints
 * or insufficient storage for a requested light atlas. Atlas creation can return RENDER_ERR_GL.
 * RENDER_ERR_SHADER means an optional program failed to link on first use.
 * Fails with RENDER_ERR_CAMERA when the view cannot be built. Presentation writes colour
 * only. The destination depth buffer retains its previous contents. Depth testing and
 * back-face culling are enabled on return after the fullscreen draw. */
render_status_t render_draw(renderer_t *renderer, const render_pass_t *pass);

/* Draw at the current tier's scene percentage, then update the initialized policy for
 * the next frame. A zeroed policy draws unchanged. A budget enables CPU and GPU timing. Pauses,
 * stage profiling, cuts, scene target replacements and failures interrupt sampling.
 * Pass one policy per view. Returns render_draw errors or RENDER_ERR_ARG on NULL. */
render_status_t render_draw_adaptive(renderer_t *renderer, const render_pass_t *pass,
                                     quality_t *quality, bool paused);

/* Finest (lowest) level requested for this reference across the views collected by the
 * last render_draw, before residency fallback. SCENE_MAX_LODS means no request, including
 * a failed draw, a stale reference or NULL renderer. Service requests between draws. */
size_t render_requested_level(const renderer_t *renderer, nn_ref_t node);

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

/* After a successful render_draw, inspect its unchanged borrowed pass. Draw the selected
 * origin and material panel over the final output. Zero the inspector before first use.
 * NULL arguments or invalid dimensions return RENDER_ERR_ARG. Invalid camera state returns
 * RENDER_ERR_CAMERA. Text beyond HUD limits returns RENDER_ERR_LIMIT. */
render_status_t render_draw_inspector(renderer_t *renderer, inspector_t *inspector,
                                      const render_pass_t *pass, inspector_step_t step);

/* GL renderer name for diagnostics. Borrowed until the current context is destroyed.
 * Call with a current context. Returns an empty string when the name is unavailable. */
const char *render_device_name(void);

/* Diagnostic read of the current context's GL error flag. Consumes one pending error. */
bool render_device_is_ok(void);

/* Count recorded names still live in the current context. Pass zero for unused names.
 * A deleted name may refer to a new object after another allocation. */
size_t render_device_count_objects(uint32_t texture, uint32_t framebuffer, uint32_t renderbuffer);

/* Reads RGBA pixels, bottom-left origin, width * height * 4 bytes.
 * Fails with RENDER_ERR_ARG on a NULL buffer or an empty viewport. */
render_status_t render_read_rgba(uint8_t *out_pixels, int32_t width_px, int32_t height_px);

/* Deletes programs and the line buffer. Safe on NULL or a zeroed renderer. */
void render_deinit(renderer_t *renderer);

#endif /* NN_RENDER_H */
