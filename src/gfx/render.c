/* render.c: draws the sky, the scene meshes, and collider lines. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gl.h"
#include "glsl.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/quality.h"
#include "nn3d/render.h"
#include "render_aa.h"
#include "render_crowd.h"
#include "render_day.h"
#include "render_forward.h"
#include "render_graph.h"
#include "render_instances.h"
#include "render_material.h"
#include "render_metrics.h"
#include "render_motion.h"
#include "render_particles.h"
#include "render_planar.h"
#include "render_post.h"
#include "render_shadow.h"
#include "render_skin.h"
#include "render_temporal.h"
#include "render_units.h"

enum {
    RENDER_ATTRIB_POSITION = 0,
    RENDER_VECTOR_FLOATS = 4,
    RENDER_LOCAL_VECTORS = LIGHTS_PER_DRAW * GLSL_VECTORS_PER_LIGHT,
    RENDER_PROXY_VECTORS = INDIRECT_MAX_SPHERES * GLSL_VECTORS_PER_SPHERE,
    RENDER_INDIRECT_VECTORS = INDIRECT_ROWS + RENDER_PROXY_VECTORS + 2,
    RENDER_AIR_UNIFORMS = 2,
    /* The 24 material, sun, fog and fixed shadow uniforms each reserve a vec4.
     * Cutoff and opacity add two more.
     * Cascades add layer count, debug tint, splits and one transform per slice.
     * Daylight adds zenith, horizon, ground, enable, falloff and three ray columns.
     * Effects add probe and response samplers, blend, gain, diffuse mip and occlusion.
     * Appearance adds response, grain, light weights, water, phase and coverage.
     * Planar adds a mat4, two scalars and a clip plane.
     * Fog uses the GGX eye. Clustered lights add an atlas sampler and a scale.
     * The extra slot below is u_local_count. */
    RENDER_BASE_UNIFORMS = 24 + 2 + 3 + SHADOW_MAX_CASCADES + 8 + 6 + 6 + MAT_ORDER + 3,
    /* Extra clip transform, depth terms, plane normal and two samplers. */
    RENDER_HYBRID_VECTORS = MAT_ORDER + 4,
    RENDER_SPARE_VECTORS = 2,
    RENDER_RESERVED_VECTORS = RENDER_BASE_UNIFORMS + RENDER_AIR_UNIFORMS + 2 + 1 +
                              RENDER_SPARE_VECTORS + RENDER_INDIRECT_VECTORS,
    RENDER_ES_FRAGMENT_VECTORS = 224,
    RENDER_VERTEX_SOURCE_BYTES = 4096,
    RENDER_MAX_SKIN_JOINTS = 128,
    /* Mesh vertex shader: three mat4 transforms, a mat3 normal matrix and the skin flag. */
    RENDER_VERTEX_RESERVED_VECTORS = 3 * MAT_ORDER + 3 + 1,
    RENDER_ES_VERTEX_VECTORS = 256,
    RENDER_ES_SKIN_JOINTS = 60,
    RENDER_POSITION_FLOATS = 3,
    RENDER_SKY_VERTICES = 3,
    RENDER_CLIP_SPAN = 2,
    RENDER_NORMAL_STRIDE = 3,
    RENDER_RGBA_BYTES = 4,
    RENDER_READ_MAX_PX = 8192,
    RENDER_FULL_PERCENT = 100,
    RENDER_ROW_X = 0,
    RENDER_ROW_Y = 1,
    RENDER_ROW_Z = 2,
    RENDER_TRANSLATION_COL = 3,
    RENDER_BOX_EDGES = 12,
    RENDER_BOX_PAIR = 2,
    RENDER_C000 = 0,
    RENDER_C100 = 1,
    RENDER_C010 = 2,
    RENDER_C110 = 3,
    RENDER_C001 = 4,
    RENDER_C101 = 5,
    RENDER_C011 = 6,
    RENDER_C111 = 7,
    RENDER_BOX_CORNERS = 8
};

_Static_assert(RENDER_RESERVED_VECTORS + RENDER_LOCAL_VECTORS + RENDER_HYBRID_VECTORS <=
               RENDER_ES_FRAGMENT_VECTORS,
               "mesh lighting must fit the minimum ES fragment budget");
_Static_assert(RENDER_VERTEX_RESERVED_VECTORS + RENDER_ES_SKIN_JOINTS * MAT_ORDER ==
               RENDER_ES_VERTEX_VECTORS, "minimum ES vertex uniform budget must fit 60 joints");

typedef enum {
    RENDER_AXIS_X = 0,
    RENDER_AXIS_Y = 1,
    RENDER_AXIS_Z = 2
} render_axis_t;

static const float RENDER_TAU = 6.28318530718f;
/* Henyey-Greenstein at g = 0.76 peaks just below eight in Lambert units. */
static const double RENDER_AIR_PEAK = 8;

/* Sign of each box corner along X, Y, Z, indexed by the RENDER_Cxyz names. */
static const vec3_t RENDER_CORNER_SIGNS[RENDER_BOX_CORNERS] = {
    [RENDER_C000] = { -1.0f, -1.0f, -1.0f },
    [RENDER_C100] = { 1.0f, -1.0f, -1.0f },
    [RENDER_C010] = { -1.0f, 1.0f, -1.0f },
    [RENDER_C110] = { 1.0f, 1.0f, -1.0f },
    [RENDER_C001] = { -1.0f, -1.0f, 1.0f },
    [RENDER_C101] = { 1.0f, -1.0f, 1.0f },
    [RENDER_C011] = { -1.0f, 1.0f, 1.0f },
    [RENDER_C111] = { 1.0f, 1.0f, 1.0f }
};

static const uint8_t RENDER_EDGES[RENDER_BOX_EDGES][RENDER_BOX_PAIR] = {
    { RENDER_C000, RENDER_C100 },
    { RENDER_C010, RENDER_C110 },
    { RENDER_C001, RENDER_C101 },
    { RENDER_C011, RENDER_C111 },
    { RENDER_C000, RENDER_C010 },
    { RENDER_C100, RENDER_C110 },
    { RENDER_C001, RENDER_C011 },
    { RENDER_C101, RENDER_C111 },
    { RENDER_C000, RENDER_C001 },
    { RENDER_C100, RENDER_C101 },
    { RENDER_C010, RENDER_C011 },
    { RENDER_C110, RENDER_C111 }
};

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define RENDER_TRY(expr)                        \
    do {                                        \
        render_status_t render_try_s_ = (expr); \
        if (render_try_s_ != RENDER_OK)         \
            return render_try_s_;               \
    } while (0)

/* Scope timing and borrowed local-light data to one prepared view. */
static render_status_t render_timed_view(renderer_t *renderer, const render_pass_t *pass,
                                         const render_mesh_program_t *mesh);

/* Issues one validated scene pass. The caller owns the optional elapsed-time scope. */
static render_status_t render_view(renderer_t *renderer, const render_pass_t *pass,
                                   const render_mesh_program_t *mesh);

/* Choose non-overlapping measurement scopes for this view. Return true for a whole-view timer. */
static bool render_begin_timing(renderer_t *renderer, const render_pass_t *pass);

/* Bind the transformed receiver only while visible from the reflective side. */
static render_status_t render_select_plane(render_mesh_batch_t *batch, planar_surface_t *surface,
                                           const draw_queue_t *queue, vec3_t eye);

/* Draw a nonrecursive reflected view if its saved image cannot be reprojected. */
static render_status_t render_capture(renderer_t *renderer, render_mesh_batch_t batch,
                                      mat4_t view, mat4_t camera);

/* Draw one linear colour view into the bound target before overlays and output mapping. */
static void render_color(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t view,
                         const render_day_view_t *day);

#ifndef NN3D_NO_INSTANCES
/* Submit the view's opaque batches before drawing the scene queue. */
static void render_groups(renderer_t *renderer, const render_pass_t *pass, mat4_t view_proj,
                          const render_day_view_t *day);
#endif

/* Avoid reading the capture while it is attached as the active output. */
static void render_bind_planar(renderer_t *renderer, const render_mesh_batch_t *batch);

/* Gather the selected program's draws once for the shadow and colour passes. */
static render_status_t render_collect(renderer_t *renderer, const render_mesh_batch_t *batch,
                                      mat4_t view, mat4_t projection);

/* Validate the borrowed scene, viewport and linear-light environment. */
static render_status_t render_validate(const render_pass_t *pass);

/* Check that the borrowed pass selects a compatible set of temporal options. */
static bool render_is_temporal_valid(const render_pass_t *pass);

/* Validate borrowed batches and animated groups before starting any draw. */
static render_status_t render_validate_groups(const render_pass_t *pass);

/* Check the display chain before touching any GL state. */
static bool render_is_chain_valid(const render_pass_t *pass);

/* Reject palettes too large for the GPU. The queue validates the scene bindings. */
static render_status_t render_check_skin_limit(const renderer_t *renderer,
                                               const render_pass_t *pass);

/* Derives the safe matrix count from the current vertex uniform budget. */
static size_t render_query_joint_limit(void);

/* True for a finite nonnegative light component or gain. */
static bool render_is_light_value(float value);

/* True for a finite factor between zero and one, inclusive. */
static bool render_is_unit_value(float value);

/* True for a finite nonnegative light colour. */
static bool render_is_light_color(vec3_t color);

/* Require finite radiance after combining the sun colour and intensity. */
static bool render_is_sun_valid(const render_env_t *env);

/* Maps a camera failure onto RENDER_ERR_CAMERA. */
static render_status_t render_from_camera(camera_status_t status);

/* Builds the mandatory scene programs. Releases partial results on failure. */
static render_status_t render_load(renderer_t *renderer);

/* Compile the screen-space receiver on first use, preserving both default variants. */
static render_status_t render_load_hybrid(renderer_t *renderer);

/* Release all scene programs, including a partial set on a failed load. */
static void render_release_programs(renderer_t *renderer);

/* Queries the fragment uniform budget once at startup. */
static bool render_has_local_capacity(void);

/* Insert the device joint count in a vertex program. Return a capacity or shader error. */
static render_status_t render_build_skin(shader_t *out, const char *vertex, const char *fragment,
                                         size_t count);

/* Resolves the common analytic sky uniforms in either program. */
static render_day_uniforms_t render_day_cache(shader_t shader);

/* Allocate a complete black cubemap for draws without a probe. */
static render_status_t render_make_reflection_fallback(renderer_t *renderer);

/* Bind the probe or its fallback on a distinct unit. */
static void render_bind_reflection(renderer_t *renderer, const render_mesh_batch_t *batch);

/* Reset the gains every view, uploading only active data once per mesh program. */
static void render_bind_indirect(const render_mesh_program_t *mesh, const indirect_t *indirect);

/* Use the general shader for clipped views, material layers and prepared skies. */
static bool render_needs_general(const render_pass_t *pass);

/* Prepare an optional mesh program. A null output warms up without reading the scene. */
static render_status_t render_prepare_mesh(renderer_t *renderer, const render_pass_t *pass,
                                           const render_mesh_program_t **out);

/* Prepare only the scene programs used by this view, before starting the GPU timer. */
static render_status_t render_prepare_view(renderer_t *renderer, const render_pass_t *pass,
                                           const render_mesh_program_t **out);

/* Try an optional program once. Leave the slot empty on failure for the usual fallback. */
static void render_prepare_variant(renderer_t *renderer, render_variant_t *slot);

/* Cache the mandatory programs' uniform locations. */
static void render_cache(renderer_t *renderer);

/* Cache the material uniforms in one mesh program. */
static void render_cache_material(render_mesh_program_t *mesh);

/* Cache the cutout program after its first successful link. */
static void render_cache_cutout(renderer_t *renderer);

/* Creates the dynamic line buffer. */
static render_status_t render_make_lines(renderer_t *renderer);

/* Deletes a buffer name when it is non-zero. */
static void render_delete_buffer(uint32_t *name);

/* Deletes a vertex-array name when it is non-zero. */
static void render_delete_array(uint32_t *name);

/* Sets the viewport. */
static void render_viewport(int32_t width_px, int32_t height_px);

/* Clears colour and depth. */
static void render_clear(vec3_t color);

/* Enables back-face culling and LEQUAL depth. */
static void render_mesh_state(void);

/* View matrix with the translation column cleared. */
static mat4_t render_view_rotation(mat4_t view);

/* Writes a uniform matrix. A negative location is skipped. */
static void render_mat4(int32_t location, mat4_t matrix);

/* Writes a 3x3 uniform. A negative location is skipped. */
static void render_mat3(int32_t location, const float *matrix);

/* Writes a vec3 uniform. A negative location is skipped. */
static void render_vec3(int32_t location, vec3_t value);

/* Sets an active scalar uniform. */
static void render_scalar(int32_t location, float value);

/* Writes a sampler unit. A negative location is skipped. */
static void render_sampler(int32_t location, int32_t unit);

/* Fills a normal matrix. Uses identity when the model is singular. */
static void render_fill_normal(float *out_normal, mat4_t model);

/* Writes the 3x3 identity into out_normal. */
static void render_identity_normal(float *out_normal);

/* Bind only present maps. All sampler units stay valid until the mesh pass ends. */
static uint64_t render_bind_map(texture_t map, int32_t unit, int32_t sampler, int32_t enabled);

/* Reduce the absolute origin in double precision before adding local coordinates on the GPU. */
static void render_bind_response(const render_mesh_batch_t *batch,
                                 const scene_material_t *material);

/* Bind optional GGX maps and count texture changes unless the program omits all three. */
static void render_bind_maps(renderer_t *renderer, const render_mesh_program_t *mesh,
                             const scene_material_t *material);

/* Normalize a validated, nonzero spot direction without overflowing float products. */
static vec3_t render_spot_axis(vec3_t direction);

/* Bind changed matrices and return the current clip when needed for meshlet selection. */
static mat4_t render_node_matrices(const renderer_t *renderer, const render_mesh_batch_t *batch,
                                   mat4_t view_proj, const draw_entry_t *entry);

/* Submit the borrowed visible entry at its selected level of detail. */
static void render_node(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t view_proj,
                        const draw_entry_t *entry);

/* Recover the camera origin from a validated rigid view matrix. */
static vec3_t render_eye(mat4_t view);

/* True if each nonnegative channel fits in a float after scaling. */
static bool render_is_scalable(vec3_t color, double intensity);

/* Derive light in a private pass. Reject unrepresentable radiance before any GL call. */
static render_status_t render_day_environment(render_pass_t *pass);

/* Compute the batch eye and optional daylight rays from either camera pose. */
static render_day_view_t render_day_view(const render_pass_t *pass, mat4_t camera,
                                         mat4_t projection);

/* Upload matching sky colours and rays to the active receiver or sky program. */
static void render_day_bind(render_day_uniforms_t uniforms, const render_pass_t *pass,
                            const render_day_view_t *view);

/* Fills the far plane without a sky mesh or texture. */
static void render_day_sky(renderer_t *renderer, const render_pass_t *pass,
                           const render_day_view_t *view);

/* Classify borrowed visible surfaces. Return NULL if they cannot share a fixed program. */
static render_variant_t *render_classify_queue(renderer_t *renderer, const scene_t *scene,
                                               const draw_queue_t *queue);

/* Select a cached program for this queue. Keep the existing program on any build failure. */
static void render_select_variant(renderer_t *renderer, render_mesh_batch_t *batch,
                                  const draw_queue_t *queue);

/* Draws every visible node under the pass's light. */
static void render_scene(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t view_proj,
                         const render_day_view_t *day);

/* Resolve opaque colour and depth before the receiver can write to either. */
static void render_snapshot(renderer_t *renderer);

/* Bind a detached copy of the visible scene and the perspective depth terms. */
static void render_bind_snapshot(renderer_t *renderer, const render_mesh_batch_t *batch,
                                 mat4_t view_proj);

/* Draw the opaque prefix without the mirror. Return the start of the blended run. */
static size_t render_hybrid_opaque(renderer_t *renderer, render_mesh_batch_t *batch,
                                   mat4_t view_proj, const render_day_view_t *day);

/* Keep depth tests, but leave opaque depths intact for every blended surface. */
static void render_begin_blend(void);

/* Draws the sky cube at the far plane. */
static void render_sky(renderer_t *renderer, const render_pass_t *pass, mat4_t view,
                       mat4_t projection);

/* Appends one line vertex. */
static void render_push(renderer_t *renderer, vec3_t point);

/* Offset on a circle in one axis plane. */
static vec3_t render_ring_offset(float radius, float angle, render_axis_t axis);

/* Appends one circle. */
static void render_ring(renderer_t *renderer, vec3_t center, float radius, render_axis_t axis);

/* Appends three circles for a sphere. */
static void render_sphere(renderer_t *renderer, vec3_t center, float radius);

/* Corner of an AABB around center. */
static vec3_t render_box_corner(vec3_t center, vec3_t half, size_t corner);

/* Appends the twelve edges of an AABB. */
static void render_box(renderer_t *renderer, vec3_t center, vec3_t half);

/* Appends one physics body. */
static void render_body(renderer_t *renderer, const scene_t *scene, const physics_body_t *body);

/* Replaces the queued lines with every physics body's wireframe. Queues
 * nothing when the pass has no physics world. */
static void render_colliders(renderer_t *renderer, const render_pass_t *pass);

/* Uploads queued lines and draws them in one colour. */
static void render_flush_lines(renderer_t *renderer, mat4_t view_proj, vec3_t color);

render_status_t render_init(renderer_t *renderer)
{
    if (renderer == NULL)
        return RENDER_ERR_ARG;
    memset(renderer, 0, sizeof(*renderer));
    if (!render_has_local_capacity())
        return RENDER_ERR_LIMIT;
    render_status_t status = render_load(renderer);
    if (status != RENDER_OK)
        return status;
    status = render_output_init(renderer);
    if (status != RENDER_OK) {
        render_deinit(renderer);
        return status;
    }
    render_cache(renderer);
    status = render_make_lines(renderer);
    if (status == RENDER_OK)
        status = render_make_reflection_fallback(renderer);
    if (status != RENDER_OK) {
        render_deinit(renderer);
        return status;
    }
#ifndef __EMSCRIPTEN__
    /* OpenGL ES and WebGL filter across cubemap faces by default. */
    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
#endif
    return RENDER_OK;
}

render_status_t render_prepare(renderer_t *renderer, const render_pass_t *pass)
{
    if (!renderer || !renderer->output.shader.program || !pass)
        return RENDER_ERR_ARG;
    if (!render_is_temporal_valid(pass))
        return RENDER_ERR_ARG;
#ifdef NN3D_NO_INSTANCES
    if (pass->batch_count || pass->crowd_count)
        return RENDER_ERR_ARG;
#endif
    RENDER_TRY(render_prepare_view(renderer, pass, NULL));
    if (pass->specialize_materials) {
        render_prepare_variant(renderer, &renderer->lambert);
        render_prepare_variant(renderer, &renderer->scalar_ggx);
    }
    if (pass->planar && pass->hybrid_reflections)
        RENDER_TRY(render_load_hybrid(renderer));
    if (pass->temporal)
        RENDER_TRY(render_temporal_init(&renderer->temporal, pass->motion_vectors));
    if (pass->fxaa)
        RENDER_TRY(render_fxaa_prepare(renderer));
    if (pass->env.bloom_strength > 0 && renderer->float_supported && !pass->force_rgba8)
        RENDER_TRY(render_prepare_bloom(renderer));
    return RENDER_OK;
}

render_status_t render_draw(renderer_t *renderer, const render_pass_t *pass)
{
    if (renderer == NULL)
        return RENDER_ERR_ARG;
    bool history = renderer->temporal.valid;
    renderer->temporal.valid = false;
    renderer->temporal.used = false;
    renderer->stats = (perf_render_t){0};
    renderer->request_slots = 0;
    RENDER_TRY(render_validate(pass));
    RENDER_TRY(render_check_skin_limit(renderer, pass));
    appearance_t neutral = appearance_default();
    render_pass_t sampled = *pass;
    render_stage_t stages[RENDER_GAME_STAGES];
    render_graph_compile(&sampled, stages);
    if (pass->appearance == NULL)
        sampled.appearance = &neutral;
    indirect_t world;
    if (pass->indirect) {
        if (indirect_resolve(pass->indirect, pass->scene, &world) != INDIRECT_OK)
            return RENDER_ERR_ARG;
        sampled.indirect = &world;
    }
    if (pass->daylight != NULL)
        RENDER_TRY(render_day_environment(&sampled));
    RENDER_TRY(render_forward_prepare(renderer, &sampled));
    pass = &sampled;
    const render_mesh_program_t *mesh = NULL;
    RENDER_TRY(render_prepare_view(renderer, pass, &mesh));
    renderer->temporal.valid = pass->temporal && history && !pass->reset_history;
    return render_timed_view(renderer, pass, mesh);
}

static render_status_t render_timed_view(renderer_t *renderer, const render_pass_t *pass,
                                         const render_mesh_program_t *mesh)
{
    assert(renderer && pass);
    bool timing = render_begin_timing(renderer, pass);
    light_list_t selected = pass->clustered_lights ? (light_list_t){0} : pass->local_lights;
    light_clusters_build(&renderer->light_clusters, selected);
    render_status_t status = render_view(renderer, pass, mesh);
    renderer->light_clusters.list = (light_list_t){0};
    renderer->light_clusters.indexed = false;
    if (status != RENDER_OK) {
        renderer->temporal.valid = false;
        renderer->request_slots = 0;
    }
    if (timing)
        render_timer_end(&renderer->timer);
    return status;
}

const char *render_device_name(void)
{
    const GLubyte *name = glGetString(GL_RENDERER);
    return name != NULL ? (const char *)name : "";
}

bool render_device_is_ok(void)
{
    return glGetError() == GL_NO_ERROR;
}

size_t render_device_count_objects(uint32_t texture, uint32_t framebuffer, uint32_t renderbuffer)
{
    size_t live = texture && glIsTexture(texture);
    live += framebuffer && glIsFramebuffer(framebuffer);
    live += renderbuffer && glIsRenderbuffer(renderbuffer);
    return live;
}

render_status_t render_read_rgba(uint8_t *out_pixels, int32_t width_px, int32_t height_px)
{
    if (out_pixels == NULL)
        return RENDER_ERR_ARG;
    if (width_px <= 0 || height_px <= 0)
        return RENDER_ERR_ARG;
    if (width_px > RENDER_READ_MAX_PX || height_px > RENDER_READ_MAX_PX)
        return RENDER_ERR_ARG;
    glReadPixels(0, 0, (GLsizei)width_px, (GLsizei)height_px, GL_RGBA, GL_UNSIGNED_BYTE,
                 out_pixels);
    return RENDER_OK;
}

void render_deinit(renderer_t *renderer)
{
    if (renderer == NULL)
        return;
    render_timer_deinit(&renderer->timer);
#ifdef NN3D_DRAW_TRACE
    render_timer_deinit(&renderer->trace_timer);
#endif
    render_forward_deinit(renderer);
#ifndef NN3D_NO_INSTANCES
    render_instances_deinit(&renderer->instances);
#endif
    render_output_deinit(renderer);
    render_shadow_deinit(renderer);
    texture_deinit(&renderer->reflection_fallback);
    render_release_programs(renderer);
    render_delete_buffer(&renderer->line_vbo);
    render_delete_array(&renderer->line_vao);
    renderer->line_count = 0;
}

const render_skin_t *render_skin_at(const renderer_t *renderer, const render_pass_t *pass,
                                    size_t slot)
{
    assert(renderer && pass && slot < SCENE_MAX_NODES);
    if (!pass->skin_count)
        return NULL;
    size_t entry = renderer->queue.skin_by_slot[slot];
    assert(entry <= pass->skin_count);
    return entry ? &pass->skins[entry - 1] : NULL;
}

void render_bind_skin(int32_t enabled, int32_t matrices, const render_skin_t *skin)
{
    assert(!skin || (skin->matrices && skin->count));
    glUniform1i(enabled, skin != NULL);
    if (skin != NULL)
        glUniformMatrix4fv(matrices, (GLsizei)skin->count, GL_FALSE, skin->matrices[0].m);
}

static bool render_begin_timing(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass);
#ifdef NN3D_DRAW_TRACE
    render_trace_frame(renderer, pass);
#endif
    bool measure = pass->measure_gpu && !pass->measure_stages;
    if (!measure && renderer->timer.pending)
        renderer->timer.discard_pending = true;
    return measure && render_timer_begin(renderer);
}

static render_status_t render_view(renderer_t *renderer, const render_pass_t *pass,
                                   const render_mesh_program_t *mesh)
{
    float aspect = (float)pass->width_px / (float)pass->height_px;
    mat4_t view, projection;
    RENDER_TRY(render_from_camera(camera_view(pass->camera, pass->scene, &view)));
    RENDER_TRY(render_from_camera(camera_projection(pass->camera, &projection, aspect)));
    bool planar = pass->planar && pass->planar->strength > 0;
    render_day_view_t day = {.eye = render_eye(view)};
    mat4_t camera = mat_identity();
    if (pass->daylight != NULL || pass->batch_count || planar) {
        if (scene_world(pass->scene, &camera, pass->camera->node.slot) != SCENE_OK)
            return RENDER_ERR_CAMERA;
        day = render_day_view(pass, camera, projection);
    }
    render_mesh_batch_t batch = {.pass = pass, .mesh = mesh, .projection = projection};
    RENDER_TRY(render_collect(renderer, &batch, view, projection));
    render_mesh_state();
    RENDER_TRY(render_shadow_map(renderer, pass));
    planar_surface_t surface;
    if (planar)
        RENDER_TRY(render_select_plane(&batch, &surface, &renderer->queue, day.eye));
    int32_t destination = 0;
    RENDER_TRY(render_target_begin(renderer, &destination, pass, planar));
    render_viewport(renderer->scene_target.width_px, renderer->scene_target.height_px);
    render_status_t status = render_capture(renderer, batch, view, camera);
    if (status != RENDER_OK) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)destination);
        return status;
    }
    if (pass->temporal)
        batch.projection = render_temporal_project(renderer, pass, view, projection);
    render_color(renderer, &batch, view, &day);
    if (pass->draw_colliders) {
        render_colliders(renderer, pass);
        render_flush_lines(renderer, mat_mul(batch.projection, view), pass->env.line_color);
    }
    render_post_present(renderer, pass, destination);
    return RENDER_OK;
}

static render_status_t render_select_plane(render_mesh_batch_t *batch, planar_surface_t *surface,
                                           const draw_queue_t *queue, vec3_t eye)
{
    assert(batch && surface && queue);
    const render_pass_t *pass = batch->pass;
    mat4_t world = pass->scene->nodes[pass->planar->node.slot].world;
    if (!planar_world(surface, pass->planar, world))
        return RENDER_ERR_ARG;
    if (vec_dot(vec_sub(eye, surface->point), surface->normal) <= 0)
        return RENDER_OK;
    for (size_t i = 0; i < queue->count; i++) {
        if (queue->entries[i].node == surface->node.slot && queue->entries[i].visible) {
            batch->surface = surface;
            break;
        }
    }
    return RENDER_OK;
}

static render_status_t render_capture(renderer_t *renderer, render_mesh_batch_t batch,
                                      mat4_t view, mat4_t camera)
{
    if (!batch.surface)
        return RENDER_OK;
    if (batch.pass->hybrid_reflections)
        RENDER_TRY(render_load_hybrid(renderer));
    mat4_t projection = batch.projection;
    render_planar_t *cache = &renderer->planar;
    const render_pass_t *pass = batch.pass;
    mat4_t mirror = planar_reflection(batch.surface);
    mat4_t reflected = mat_mul(view, mirror);
    batch.capturing = true;
    RENDER_TRY(render_collect(renderer, &batch, reflected, projection));
    planar_view_t current = {
        .surface = *batch.surface, .camera = camera, .projection = projection,
        .width_px = pass->width_px, .height_px = pass->height_px,
        .floating = cache->target.floating, .content = render_planar_content(renderer, pass),
        .indirect_revision = indirect_revision(pass->indirect)
    };
    if (!planar_needs_capture(&cache->captured, &current))
        return RENDER_OK;

    render_day_view_t day = render_day_view(pass, mat_mul(mirror, camera), projection);
    vec3_t normal = batch.surface->normal;
    day.clip_plane[RENDER_ROW_X] = normal.x;
    day.clip_plane[RENDER_ROW_Y] = normal.y;
    day.clip_plane[RENDER_ROW_Z] = normal.z;
    day.clip_plane[RENDER_TRANSLATION_COL] = -vec_dot(normal, batch.surface->point);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, cache->target.framebuffer);
    render_color(renderer, &batch, reflected, &day);
    GLuint draw = renderer->scene_samples ? renderer->msaa.framebuffer :
                                           renderer->scene_target.framebuffer;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    cache->clip = mat_mul(projection, reflected);
    cache->captured = current;
    cache->captures++;
    return RENDER_OK;
}

static void render_color(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t view,
                         const render_day_view_t *day)
{
    const render_pass_t *pass = batch->pass;
    mat4_t projection = batch->projection;
    render_clear(pass->env.clear_color);
    if (pass->daylight != NULL)
        render_day_sky(renderer, pass, day);
    else if (pass->sky != NULL)
        render_sky(renderer, pass, view, projection);
    mat4_t view_proj = mat_mul(projection, view);
    if (pass->clustered_lights)
        render_forward_upload(renderer, pass->local_lights, view_proj);
    /* Reflection reverses winding for world geometry, including instanced draws. */
    if (batch->capturing)
        glFrontFace(GL_CW);
#ifndef NN3D_NO_INSTANCES
    render_groups(renderer, pass, view_proj, day);
#endif
    if (!batch->capturing && pass->depth_pyramid) {
        depth_view_t raster = {
            .clip = view_proj, .width_px = renderer->scene_target.width_px,
            .height_px = renderer->scene_target.height_px
        };
        depth_filter(pass->depth_pyramid, &renderer->queue, pass->scene, raster);
    }
    render_scene(renderer, batch, view_proj, day);
    if (!batch->capturing && pass->motion_vectors)
        render_motion_draw(renderer, pass, view_proj);
    const particle_gpu_t *particles = pass->particles;
    if (particles && !batch->capturing) {
        const particle_ops_t *ops = particles->ops;
        ops->draw(particles, renderer, view, projection);
    }
    if (batch->capturing)
        glFrontFace(GL_CCW);
}

#ifndef NN3D_NO_INSTANCES
static void render_groups(renderer_t *renderer, const render_pass_t *pass, mat4_t view_proj,
                          const render_day_view_t *day)
{
    assert(renderer && pass && day);
    if (pass->batch_count)
        render_instances_draw(renderer, pass, view_proj, day);
    if (pass->crowd_count) {
        render_crowd_view_t crowd_view = {.pass = pass, .day = day, .view_proj = view_proj};
        for (size_t i = 0; i < pass->crowd_count; ++i) {
            const crowd_t *group = pass->crowds[i];
            if (group->count)
                group->draw(group, renderer, &crowd_view);
        }
    }
}
#endif

static render_status_t render_collect(renderer_t *renderer, const render_mesh_batch_t *batch,
                                      mat4_t view, mat4_t projection)
{
    assert(renderer && batch && batch->pass && batch->mesh);
    const render_pass_t *pass = batch->pass;
    /* Preserve output-resolution LOD and the one-pixel occlusion guard. Reflected,
     * jittered and downscaled views do not share the main output raster. */
    bool scaled = pass->scene_percent && pass->scene_percent < RENDER_FULL_PERCENT;
    bool occlude = !batch->capturing && !pass->temporal && !scaled;
    /* Temporal jitter changes the final clip after collection. Depth filtering
     * can change recorded visibility, even with an unchanged camera. */
    bool cache = !batch->capturing && !pass->temporal && !pass->depth_pyramid;
    draw_view_t gather = {
        .commands = cache && !pass->occluder ? pass->commands : NULL,
        .view = view, .projection = projection, .height_px = pass->height_px,
        .program = batch->mesh->shader.program, .shadows = pass->env.shadow.strength > 0,
        .skins = pass->skins, .skin_count = pass->skin_count,
        .wind_dir = pass->env.wind_dir, .wind_strength_m = pass->env.wind_strength_m,
        .wind_time_s = pass->env.wind_time_s, .width_px = pass->width_px,
        .occluder = occlude ? pass->occluder : NULL
    };
    return render_collect_view(renderer, pass->scene, gather, batch->capturing);
}

static bool render_has_local_capacity(void)
{
    GLint budget = 0;
#ifdef __EMSCRIPTEN__
    glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_VECTORS, &budget);
#else
    glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, &budget);
    budget /= RENDER_VECTOR_FLOATS;
#endif
    return budget >= RENDER_RESERVED_VECTORS + RENDER_LOCAL_VECTORS;
}

static render_status_t render_check_skin_limit(const renderer_t *renderer,
                                               const render_pass_t *pass)
{
    assert(renderer && pass && pass->scene);
    if (pass->skin_count > SCENE_MAX_NODES || pass->skin_count > pass->scene->count ||
        (pass->skin_count && !pass->skins))
        return RENDER_ERR_ARG;
    for (size_t i = 0; i < pass->skin_count; ++i) {
        if (pass->skins[i].count > renderer->max_skin_joints)
            return RENDER_ERR_LIMIT;
    }
    return RENDER_OK;
}

static size_t render_query_joint_limit(void)
{
    GLint vectors = 0;
#ifdef __EMSCRIPTEN__
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_VECTORS, &vectors);
#else
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_COMPONENTS, &vectors);
    vectors /= MAT_ORDER;
#endif
    /* Each palette matrix occupies four vectors. Bound shader size on high-limit devices. */
    if (vectors <= RENDER_VERTEX_RESERVED_VECTORS)
        return 0;
    size_t count = (size_t)(vectors - RENDER_VERTEX_RESERVED_VECTORS) / MAT_ORDER;
    return count < RENDER_MAX_SKIN_JOINTS ? count : RENDER_MAX_SKIN_JOINTS;
}

static render_status_t render_load(renderer_t *renderer)
{
    assert(renderer);
    size_t count = render_query_joint_limit();
    if (!count)
        return RENDER_ERR_LIMIT;
    renderer->max_skin_joints = count;
    render_status_t status = render_build_skin(&renderer->mesh.shader, GLSL_MESH_VERT,
                                                GLSL_OPAQUE_FRAG, count);
    if (status == RENDER_OK)
        status = render_build_skin(&renderer->line, GLSL_LINE_VERT, GLSL_LINE_FRAG, count);
    if (status != RENDER_OK)
        render_release_programs(renderer);
    return status;
}

static render_status_t render_build_skin(shader_t *out, const char *vertex, const char *fragment,
                                         size_t count)
{
    assert(out && vertex && fragment && count);
    char source[RENDER_VERTEX_SOURCE_BYTES] = {0};
    /* Deviation: snprintf returns int, including negative values on error. */
    int length = snprintf(source, sizeof(source), vertex, count);
    if (length < 0 || (size_t)length >= sizeof(source))
        return RENDER_ERR_LIMIT;
    return shader_build(out, source, fragment) == SHADER_OK ? RENDER_OK : RENDER_ERR_SHADER;
}

static render_status_t render_load_hybrid(renderer_t *renderer)
{
    assert(renderer);
    render_mesh_program_t *mesh = &renderer->hybrid_mesh;
    if (mesh->shader.program)
        return RENDER_OK;
    RENDER_TRY(render_build_skin(&mesh->shader, GLSL_MESH_VERT, GLSL_HYBRID_FRAG,
                                 renderer->max_skin_joints));
    render_cache_mesh(mesh);
    renderer->screen_color = shader_uniform(mesh->shader, "u_screen_color");
    renderer->screen_depth = shader_uniform(mesh->shader, "u_screen_depth");
    renderer->screen_clip = shader_uniform(mesh->shader, "u_screen_clip");
    renderer->depth_terms = shader_uniform(mesh->shader, "u_depth_terms");
    renderer->plane_normal = shader_uniform(mesh->shader, "u_plane_normal");
    return RENDER_OK;
}

static void render_release_programs(renderer_t *renderer)
{
    assert(renderer != NULL);
    shader_deinit(&renderer->cutout_shadow);
    shader_deinit(&renderer->mesh.shader);
    shader_deinit(&renderer->masked_mesh.shader);
    shader_deinit(&renderer->lit_mesh.shader);
    shader_deinit(&renderer->hybrid_mesh.shader);
    shader_deinit(&renderer->lambert.mesh.shader);
    shader_deinit(&renderer->scalar_ggx.mesh.shader);
    renderer->mesh_program = 0;
    shader_deinit(&renderer->sky);
    shader_deinit(&renderer->day);
    shader_deinit(&renderer->line);
}

void render_cache_mesh(render_mesh_program_t *mesh)
{
    assert(mesh && mesh->shader.program);
    render_shadow_cache(&mesh->shadow, mesh->shader);
    mesh->lighting = render_cache_lighting(mesh->shader);
    mesh->local = shader_uniform(mesh->shader, "u_local[0]");
    mesh->local_count = shader_uniform(mesh->shader, "u_local_count");
    mesh->forward_map = shader_uniform(mesh->shader, "u_forward_map");
    mesh->forward_scale = shader_uniform(mesh->shader, "u_forward_scale");
    mesh->response = shader_uniform(mesh->shader, "u_response");
    mesh->grain = shader_uniform(mesh->shader, "u_grain");
    mesh->weights = shader_uniform(mesh->shader, "u_weights");
    mesh->water = shader_uniform(mesh->shader, "u_water");
    mesh->phase = shader_uniform(mesh->shader, "u_phase");
    mesh->mvp = shader_uniform(mesh->shader, "u_mvp");
    mesh->skinned = shader_uniform(mesh->shader, "u_skinned");
    mesh->skin = shader_uniform(mesh->shader, "u_skin[0]");
    render_cache_material(mesh);
    mesh->normal = shader_uniform(mesh->shader, "u_normal");
    mesh->tint = shader_uniform(mesh->shader, "u_tint");
    mesh->albedo = shader_uniform(mesh->shader, "u_albedo");
    mesh->fog_density = shader_uniform(mesh->shader, "u_fog_density");
    mesh->planar_map = shader_uniform(mesh->shader, "u_planar_map");
    mesh->planar_clip = shader_uniform(mesh->shader, "u_planar_clip");
    mesh->planar_strength = shader_uniform(mesh->shader, "u_planar_strength");
}

static render_day_uniforms_t render_day_cache(shader_t shader)
{
    return (render_day_uniforms_t){
        .rays = shader_uniform(shader, "u_rays"),
        .zenith = shader_uniform(shader, "u_zenith"),
        .horizon = shader_uniform(shader, "u_horizon"),
        .optical_depth = shader_uniform(shader, "u_optical_depth"),
        .sky_gain = shader_uniform(shader, "u_sky_gain")
    };
}

render_lighting_t render_cache_lighting(shader_t shader)
{
    assert(shader.program);
    return (render_lighting_t){
        .sky = render_day_cache(shader),
        .day = shader_uniform(shader, "u_day"),
        .clip_plane = shader_uniform(shader, "u_clip_plane"),
        .eye = shader_uniform(shader, "u_eye"),
        .ground = shader_uniform(shader, "u_ground"),
        .falloff = shader_uniform(shader, "u_falloff"),
        .light = shader_uniform(shader, "u_light_dir"),
        .sun = shader_uniform(shader, "u_sun"),
        .ambient = shader_uniform(shader, "u_ambient"),
        .fog_color = shader_uniform(shader, "u_fog_color")
    };
}

static bool render_needs_general(const render_pass_t *pass)
{
    assert(pass && pass->scene);
    const scene_t *scene = pass->scene;
    const skybox_t *probe = pass->reflection_probe;
    if (probe && pass->env.reflection_strength > 0 && texture_is_live(probe->radiance))
        return true;
    if ((pass->planar && pass->planar->strength > 0) || scene->count > SCENE_MAX_NODES)
        return true;
    for (size_t i = 0; i < scene->count; ++i) {
        const scene_node_t *node = &scene->nodes[i];
        if (!node->occupied || !node->visible)
            continue;
        const scene_material_t *material = &node->material;
        if (material->blend != SCENE_OPAQUE || material->clearcoat > 0 ||
            material->transmission > 0)
            return true;
    }
    return false;
}

static render_status_t render_prepare_mesh(renderer_t *renderer, const render_pass_t *pass,
                                           const render_mesh_program_t **out)
{
    assert(renderer && pass);
    bool local = pass->local_lights.count != 0;
    if (out && !local && !render_needs_general(pass)) {
        *out = &renderer->mesh;
        return RENDER_OK;
    }
    render_mesh_program_t *mesh = local ? &renderer->lit_mesh : &renderer->masked_mesh;
    if (!mesh->shader.program) {
        const char *source = local ? GLSL_LOCAL_FRAG : GLSL_MESH_FRAG;
        RENDER_TRY(render_build_skin(&mesh->shader, GLSL_MESH_VERT, source,
                                     renderer->max_skin_joints));
        render_cache_mesh(mesh);
    }
    if (out)
        *out = mesh;
    return RENDER_OK;
}

static render_status_t render_prepare_view(renderer_t *renderer, const render_pass_t *pass,
                                           const render_mesh_program_t **out)
{
    assert(renderer && pass);
    size_t limit = renderer->max_skin_joints;
    RENDER_TRY(render_prepare_mesh(renderer, pass, out));
    if (pass->env.shadow.strength > 0 && !renderer->cutout_shadow.program) {
        RENDER_TRY(render_build_skin(&renderer->cutout_shadow, GLSL_CUTOUT_VERT,
                                     GLSL_CUTOUT_FRAG, limit));
        render_cache_cutout(renderer);
    }
    if (pass->daylight && !renderer->day.program) {
        if (shader_build(&renderer->day, GLSL_DAY_VERT, GLSL_DAY_FRAG) != SHADER_OK)
            return RENDER_ERR_SHADER;
        renderer->day_sky = render_day_cache(renderer->day);
        renderer->day_sun = shader_uniform(renderer->day, "u_sun");
        renderer->day_light = shader_uniform(renderer->day, "u_light_dir");
    }
    if (!pass->daylight && pass->sky && !renderer->sky.program) {
        if (shader_build(&renderer->sky, GLSL_SKY_VERT, GLSL_SKY_FRAG) != SHADER_OK)
            return RENDER_ERR_SHADER;
        renderer->sky_intensity = shader_uniform(renderer->sky, "u_sky_intensity");
        renderer->sky_view_proj = shader_uniform(renderer->sky, "u_view_proj");
        renderer->sky_sampler = shader_uniform(renderer->sky, "u_sky");
    }
#ifndef NN3D_NO_INSTANCES
    if (pass->batch_count && !renderer->instances.vao)
        RENDER_TRY(render_instances_init(&renderer->instances));
    if (pass->batch_count && pass->appearance && pass->appearance->lighting.light_props)
        RENDER_TRY(render_props_init(&renderer->instances));
#endif
    return RENDER_OK;
}

static void render_prepare_variant(renderer_t *renderer, render_variant_t *slot)
{
    assert(renderer && slot);
    if (slot->attempted)
        return;
    slot->attempted = true;
    const char *source = slot == &renderer->scalar_ggx ? GLSL_SCALAR_FRAG : GLSL_LAMBERT_FRAG;
    size_t count = renderer->max_skin_joints;
    if (render_build_skin(&slot->mesh.shader, GLSL_MESH_VERT, source, count) == RENDER_OK)
        render_cache_mesh(&slot->mesh);
}

static void render_cache(renderer_t *renderer)
{
    assert(renderer && renderer->mesh.shader.program && renderer->line.program);
    render_cache_mesh(&renderer->mesh);
    renderer->line_skinned = shader_uniform(renderer->line, "u_skinned");
    renderer->line_skin = shader_uniform(renderer->line, "u_skin[0]");
    renderer->line_mvp = shader_uniform(renderer->line, "u_mvp");
    renderer->line_clamp_near = shader_uniform(renderer->line, "u_clamp_near");
    renderer->line_color = shader_uniform(renderer->line, "u_color");
}

static void render_cache_material(render_mesh_program_t *mesh)
{
    assert(mesh && mesh->shader.program);
    mesh->cutoff = shader_uniform(mesh->shader, "u_cutoff");
    mesh->opacity = shader_uniform(mesh->shader, "u_opacity");
    mesh->model = shader_uniform(mesh->shader, "u_model");
    mesh->sky_ambient = shader_uniform(mesh->shader, "u_sky_ambient");
    mesh->reflection_probe = shader_uniform(mesh->shader, "u_reflection_probe");
    mesh->reflection_strength = shader_uniform(mesh->shader, "u_reflection_strength");
    mesh->reflection_intensity = shader_uniform(mesh->shader, "u_reflection_intensity");
    mesh->ibl_level = shader_uniform(mesh->shader, "u_ibl_level");
    mesh->ibl_response = shader_uniform(mesh->shader, "u_ibl_response");
    mesh->indirect = shader_uniform(mesh->shader, "u_indirect");
    mesh->indirect_grid = shader_uniform(mesh->shader, "u_indirect_grid");
    mesh->indirect_field = shader_uniform(mesh->shader, "u_indirect_field[0]");
    mesh->indirect_spheres = shader_uniform(mesh->shader, "u_indirect_spheres[0]");
    mesh->occlusion_strength = shader_uniform(mesh->shader, "u_occlusion_strength");
    mesh->ggx = shader_uniform(mesh->shader, "u_ggx");
    mesh->metallic = shader_uniform(mesh->shader, "u_metallic");
    mesh->finish = shader_uniform(mesh->shader, "u_finish");
    mesh->emissive = shader_uniform(mesh->shader, "u_emissive");
    mesh->emissive_map = shader_uniform(mesh->shader, "u_emissive_map");
    mesh->has_emissive = shader_uniform(mesh->shader, "u_has_emissive");
    mesh->normal_map = shader_uniform(mesh->shader, "u_normal_map");
    mesh->has_normal = shader_uniform(mesh->shader, "u_has_normal");
    mesh->normal_scale = shader_uniform(mesh->shader, "u_normal_scale");
    mesh->packed_map = shader_uniform(mesh->shader, "u_packed_map");
    mesh->has_packed = shader_uniform(mesh->shader, "u_has_packed");
}

static void render_cache_cutout(renderer_t *renderer)
{
    assert(renderer && renderer->cutout_shadow.program);
    renderer->cutout_skinned = shader_uniform(renderer->cutout_shadow, "u_skinned");
    renderer->cutout_skin = shader_uniform(renderer->cutout_shadow, "u_skin[0]");
    renderer->cutout_mvp = shader_uniform(renderer->cutout_shadow, "u_mvp");
    renderer->cutout_clamp_near = shader_uniform(renderer->cutout_shadow, "u_clamp_near");
    renderer->cutout_albedo = shader_uniform(renderer->cutout_shadow, "u_albedo");
    renderer->cutout_threshold = shader_uniform(renderer->cutout_shadow, "u_cutoff");
}

static render_status_t render_make_lines(renderer_t *renderer)
{
    GLuint vao = 0;

    glGenVertexArrays(1, &vao);
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    if (vao == 0 || vbo == 0) {
        if (vbo != 0)
            glDeleteBuffers(1, &vbo);
        if (vao != 0)
            glDeleteVertexArrays(1, &vao);
        return RENDER_ERR_GL;
    }
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glEnableVertexAttribArray(RENDER_ATTRIB_POSITION);
    glVertexAttribPointer(RENDER_ATTRIB_POSITION, RENDER_POSITION_FLOATS, GL_FLOAT, GL_FALSE,
                          (GLsizei)sizeof(render_vert_t), 0);
    glBindVertexArray(0);
    renderer->line_vao = (uint32_t)vao;
    renderer->line_vbo = (uint32_t)vbo;
    assert(renderer->line_vao != 0);
    return RENDER_OK;
}

static render_status_t render_validate(const render_pass_t *pass)
{
    if (pass == NULL)
        return RENDER_ERR_ARG;
    if (pass->appearance != NULL && !appearance_is_valid(pass->appearance))
        return RENDER_ERR_ARG;
    if (pass->daylight != NULL && !daylight_is_valid(pass->daylight))
        return RENDER_ERR_ARG;
    const render_env_t *env = &pass->env;
    if (env->tone < RENDER_TONE_ACES || env->tone > RENDER_TONE_NONE ||
        !render_is_light_value(env->exposure) || !render_is_sun_valid(env) ||
        !render_is_light_value(env->sky_intensity) || !render_is_light_value(env->ambient) ||
        !render_is_light_color(env->sky_ambient) ||
        !render_is_unit_value(env->reflection_strength) ||
        !render_is_chain_valid(pass))
        return RENDER_ERR_ARG;
    if (pass->samples != 0 && pass->samples != RENDER_MSAA_2X &&
        pass->samples != RENDER_MSAA_4X)
        return RENDER_ERR_ARG;
    if (!render_is_temporal_valid(pass) ||
        !quality_scene_pixels(pass->width_px, pass->scene_percent))
        return RENDER_ERR_ARG;
    if (!light_list_is_valid(pass->local_lights))
        return RENDER_ERR_ARG;
    if (pass->scene == NULL || pass->camera == NULL)
        return RENDER_ERR_ARG;
    if (pass->planar && pass->planar->strength != 0) {
        size_t slot = NN_NONE;
        if (!planar_is_valid(pass->planar) ||
            scene_resolve_ref(pass->scene, &slot, pass->planar->node) != SCENE_OK)
            return RENDER_ERR_ARG;
    }
    if (pass->width_px <= 0 || pass->height_px <= 0)
        return RENDER_ERR_ARG;
    if (pass->width_px > RENDER_READ_MAX_PX || pass->height_px > RENDER_READ_MAX_PX)
        return RENDER_ERR_ARG;
    return render_validate_groups(pass);
}

static bool render_is_temporal_valid(const render_pass_t *pass)
{
    assert(pass);
    if (pass->temporal)
        return pass->samples == 0;
    return !pass->motion_vectors && !pass->supersample;
}

static render_status_t render_validate_groups(const render_pass_t *pass)
{
    assert(pass);
#ifdef NN3D_NO_INSTANCES
    return pass->batch_count || pass->crowd_count ? RENDER_ERR_ARG : RENDER_OK;
#else
    if (pass->crowd_count > SIZE_MAX / sizeof(*pass->crowds))
        return RENDER_ERR_LIMIT;
    for (size_t i = 0; i < pass->crowd_count; ++i)
        if (!pass->crowds || !pass->crowds[i])
            return RENDER_ERR_ARG;
    return render_instances_validate(pass);
#endif
}

static bool render_is_chain_valid(const render_pass_t *pass)
{
    assert(pass != NULL);
    const render_env_t *env = &pass->env;
    if (!render_is_unit_value(env->bloom_strength) ||
        !isfinite(pass->time_s) || pass->stage_count > RENDER_GAME_STAGES ||
        (pass->stage_count != 0 && pass->stages == NULL) ||
        (pass->post && (!render_post_is_live(pass->post) || pass->post->stage_sampler >= 0)))
        return false;
    const render_stage_t *stages = pass->stages;
    for (size_t i = 0; i < pass->stage_count; i++) {
        const render_stage_t *stage = &stages[i];
        const render_post_t *program = stage->program;
        if (!render_post_is_live(program) || stage->divisor == 0 ||
            stage->secondary > i || (stage->secondary != 0) != (program->stage_sampler >= 0) ||
            (stage->input != RENDER_DISPLAY && stage->input != RENDER_PREVIOUS) ||
            (i + 1 == pass->stage_count && pass->post == NULL && stage->divisor != 1))
            return false;
    }
    return true;
}

static bool render_is_light_value(float value)
{
    return isfinite(value) && value >= 0;
}

static bool render_is_unit_value(float value)
{
    return value >= 0 && value <= 1;
}

static bool render_is_light_color(vec3_t color)
{
    return render_is_light_value(color.x) && render_is_light_value(color.y) &&
           render_is_light_value(color.z);
}

static bool render_is_sun_valid(const render_env_t *env)
{
    assert(env != NULL);
    vec3_t color = env->sun_color;
    if (!render_is_light_value(env->sun_intensity) || !render_is_light_color(color))
        return false;
    return render_is_scalable(color, env->sun_intensity);
}

static bool render_is_scalable(vec3_t color, double intensity)
{
    assert(isfinite(intensity) && intensity >= 0);
    /* Promote before the multiply so the validation itself cannot overflow. */
    return color.x * intensity <= FLT_MAX && color.y * intensity <= FLT_MAX &&
           color.z * intensity <= FLT_MAX;
}

static render_status_t render_from_camera(camera_status_t status)
{
    if (status != CAMERA_OK)
        return RENDER_ERR_CAMERA;
    return RENDER_OK;
}

static void render_viewport(int32_t width_px, int32_t height_px)
{
    glViewport(0, 0, (GLsizei)width_px, (GLsizei)height_px);
}

static void render_mesh_state(void)
{
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
}

static void render_clear(vec3_t color)
{
    glClearColor(color.x, color.y, color.z, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void render_sky(renderer_t *renderer, const render_pass_t *pass, mat4_t view,
                       mat4_t projection)
{
    assert(renderer != NULL && pass != NULL && pass->sky != NULL);
    mat4_t view_proj = mat_mul(projection, render_view_rotation(view));

    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    render_bind_program(renderer, renderer->sky);
    render_mat4(renderer->sky_view_proj, view_proj);
    render_sampler(renderer->sky_sampler, RENDER_UNIT_ALBEDO);
    const skybox_t *sky = pass->sky;
    render_scalar(renderer->sky_intensity, pass->env.sky_intensity);
#ifdef NN3D_DRAW_TRACE
    render_trace_begin(renderer, RENDER_TRACE_SKY, sky->mesh.vao, NN_REF_NONE);
#endif
    skybox_draw(sky);
#ifdef NN3D_DRAW_TRACE
    render_trace_end(renderer);
#endif
    renderer->stats.texture_binds++; /* skybox_draw binds its cubemap once. */
    render_count_mesh(renderer, sky->mesh);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
}

static vec3_t render_eye(mat4_t view)
{
    /* The view translation is -R * eye. Forward is the negative Z column. */
    vec3_t offset = mat_translation(view);
    return vec_make(-vec_dot(mat_right(view), offset), -vec_dot(mat_up_axis(view), offset),
                    vec_dot(mat_forward(view), offset));
}

static render_status_t render_day_environment(render_pass_t *pass)
{
    assert(pass != NULL && pass->daylight != NULL);
    const daylight_t *day = pass->daylight;
    double sky = pass->env.sky_intensity;
    if (!render_is_scalable(day->colors.zenith, sky) ||
        !render_is_scalable(day->colors.ground, sky) ||
        !render_is_scalable(day->colors.horizon, sky))
        return RENDER_ERR_ARG;
    float visible = daylight_visibility(day);
    pass->env.light_dir = vec_scale(day->direction, -1);
    pass->env.sun_color = day->colors.sun;
    pass->env.sun_intensity = day->colors.intensity * visible;
    pass->env.shadow.strength *= visible;
    /* Account for the disc as well as the peak sky radiance. */
    double gain = pass->env.sun_intensity * (1 + sky * RENDER_AIR_PEAK);
    if (day->optics.rayleigh.x > 0 && !render_is_scalable(pass->env.sun_color, gain))
        return RENDER_ERR_ARG;
    return render_is_sun_valid(&pass->env) ? RENDER_OK : RENDER_ERR_ARG;
}

static render_day_view_t render_day_view(const render_pass_t *pass, mat4_t camera,
                                         mat4_t projection)
{
    assert(pass && pass->width_px > 0 && pass->height_px > 0);
    if (!pass->daylight)
        return (render_day_view_t){.eye = mat_translation(camera)};
    vec3_t x = vec_scale(mat_right(camera), 1 / projection.m[0]);
    vec3_t y = vec_scale(mat_up_axis(camera), 1 / projection.m[MAT_ORDER + 1]);
    vec3_t origin = vec_sub(mat_forward(camera), vec_add(x, y));
    int32_t width = quality_scene_pixels(pass->width_px, pass->scene_percent);
    int32_t height = quality_scene_pixels(pass->height_px, pass->scene_percent);
    vec3_t dx = vec_scale(x, (float)RENDER_CLIP_SPAN / (float)width);
    vec3_t dy = vec_scale(y, (float)RENDER_CLIP_SPAN / (float)height);
    return (render_day_view_t){
        .rays = {dx.x, dx.y, dx.z, dy.x, dy.y, dy.z, origin.x, origin.y, origin.z},
        .eye = mat_translation(camera)
    };
}

static void render_day_bind(render_day_uniforms_t uniforms, const render_pass_t *pass,
                            const render_day_view_t *view)
{
    assert(pass && pass->daylight && view);
    const daylight_t *day = pass->daylight;
    const daylight_colors_t *colors = &day->colors;
    render_mat3(uniforms.rays, view->rays);
    render_vec3(uniforms.zenith, vec_scale(colors->zenith, pass->env.sky_intensity));
    render_vec3(uniforms.horizon, vec_scale(colors->horizon, pass->env.sky_intensity));
    vec3_t depth = day->optics.rayleigh;
    glUniform4f(uniforms.optical_depth, depth.x, depth.y, depth.z, day->optics.mie);
    render_scalar(uniforms.sky_gain, pass->env.sky_intensity);
}

static void render_day_sky(renderer_t *renderer, const render_pass_t *pass,
                           const render_day_view_t *view)
{
    assert(renderer && pass && pass->daylight && view);
    glDepthMask(GL_FALSE);
    render_bind_program(renderer, renderer->day);
    render_day_bind(renderer->day_sky, pass, view);
    render_vec3(renderer->day_light, pass->env.light_dir);
    render_vec3(renderer->day_sun, vec_scale(pass->env.sun_color, pass->env.sun_intensity));
    glBindVertexArray(renderer->line_vao);
#ifdef NN3D_DRAW_TRACE
    render_trace_begin(renderer, RENDER_TRACE_SKY, 0, NN_REF_NONE);
#endif
    glDrawArrays(GL_TRIANGLES, 0, RENDER_SKY_VERTICES);
#ifdef NN3D_DRAW_TRACE
    render_trace_end(renderer);
#endif
    renderer->stats.draw_calls++;
    renderer->stats.triangles++;
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

static render_status_t render_make_reflection_fallback(renderer_t *renderer)
{
    assert(renderer != NULL);
    GLuint name = 0;
    glGenTextures(1, &name);
    if (name == 0)
        return RENDER_ERR_GL;
    renderer->reflection_fallback = (texture_t){.id = name, .width_px = 1, .height_px = 1};
    glBindTexture(GL_TEXTURE_CUBE_MAP, name);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    const uint8_t black[TEXTURE_CHANNELS] = {0};
    for (GLenum face = 0; face < TEXTURE_CUBE_FACES; face++)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, 1, 1, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, black);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    return RENDER_OK;
}

static void render_bind_reflection(renderer_t *renderer, const render_mesh_batch_t *batch)
{
    assert(renderer && batch && batch->pass && batch->mesh);
    const render_pass_t *pass = batch->pass;
    const render_mesh_program_t *mesh = batch->mesh;
    const skybox_t *probe = pass->reflection_probe;
    float strength = probe && texture_is_live(probe->texture) ? pass->env.reflection_strength : 0;
    assert(render_is_unit_value(strength));
    render_sampler(mesh->reflection_probe, RENDER_UNIT_REFLECTION);
    render_scalar(mesh->reflection_strength, strength);
    GLuint texture = strength > 0 ? probe->texture.id : renderer->reflection_fallback.id;
    if (strength > 0)
        render_scalar(mesh->reflection_intensity, pass->env.sky_intensity);
    bool prepared = strength > 0 && texture_is_live(probe->radiance) &&
                    texture_is_live(probe->response);
    render_scalar(mesh->ibl_level, prepared ? SKYBOX_DIFFUSE_LEVEL : 0);
    render_sampler(mesh->ibl_response, prepared ? RENDER_UNIT_IBL : RENDER_UNIT_ALBEDO);
    if (prepared) {
        texture = probe->radiance.id;
        glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_IBL);
        render_bind_texture(renderer, GL_TEXTURE_2D, probe->response.id);
    }
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_REFLECTION);
    render_bind_texture(renderer, GL_TEXTURE_CUBE_MAP, texture);
    glActiveTexture(GL_TEXTURE0);
}

static void render_bind_indirect(const render_mesh_program_t *mesh, const indirect_t *indirect)
{
    assert(mesh && (!indirect || indirect->scene.count <= INDIRECT_MAX_SPHERES));
    if (!indirect) {
        glUniform4f(mesh->indirect, 0, 0, 0, 0);
        return;
    }
    size_t count = indirect->scene.count;
    glUniform4f(mesh->indirect, indirect->baked, indirect->live, indirect->reflection,
                (float)count);
    if (indirect->baked > 0) {
        const indirect_field_t *field = indirect->field;
        vec3_t c = field->center;
        glUniform4f(mesh->indirect_grid, c.x, c.y, c.z, field->spacing_m);
        glUniform4fv(mesh->indirect_field, INDIRECT_ROWS, field->coefficients);
    }
    if (!count || (indirect->live == 0 && indirect->reflection == 0))
        return;
    float data[RENDER_PROXY_VECTORS * RENDER_VECTOR_FLOATS];
    for (size_t i = 0; i < count; ++i) {
        const indirect_sphere_t *s = &indirect->scene.spheres[i];
        float packed[] = {
            s->center.x, s->center.y, s->center.z, s->radius_m,
            s->albedo.x, s->albedo.y, s->albedo.z, 0,
            s->emission.x, s->emission.y, s->emission.z, 0
        };
        memcpy(data + i * GLSL_VECTORS_PER_SPHERE * RENDER_VECTOR_FLOATS, packed,
               sizeof(packed));
    }
    glUniform4fv(mesh->indirect_spheres, (GLsizei)(count * GLSL_VECTORS_PER_SPHERE), data);
}

void render_bind_lighting(const render_lighting_t *light, const render_pass_t *pass,
                          const render_day_view_t *day)
{
    assert(light && pass && day);
    glUniform1i(light->day, pass->daylight != NULL);
    if (light->clip_plane >= 0)
        glUniform4fv(light->clip_plane, 1, day->clip_plane);
    render_vec3(light->eye, day->eye);
    if (pass->daylight != NULL) {
        const daylight_t *sample = pass->daylight;
        const daylight_colors_t *colors = &sample->colors;
        render_day_bind(light->sky, pass, day);
        render_scalar(light->falloff, colors->falloff_per_m);
        render_vec3(light->ground, vec_scale(colors->ground, pass->env.sky_intensity));
    }
    render_vec3(light->light, pass->env.light_dir);
    render_vec3(light->fog_color, pass->env.fog_color);
    render_scalar(light->ambient, pass->env.ambient);
    render_vec3(light->sun, vec_scale(pass->env.sun_color, pass->env.sun_intensity));
}

static void render_bind_planar(renderer_t *renderer, const render_mesh_batch_t *batch)
{
    const render_mesh_program_t *mesh = batch->mesh;
    render_scalar(mesh->planar_strength, 0);
    if (!batch->surface || batch->capturing) {
        render_sampler(mesh->planar_map, RENDER_UNIT_ALBEDO);
        return;
    }
    render_mat4(mesh->planar_clip, renderer->planar.clip);
    render_sampler(mesh->planar_map, RENDER_UNIT_PLANAR);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_PLANAR);
    render_bind_texture(renderer, GL_TEXTURE_2D, renderer->planar.target.color);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
}

void render_bind_surfaces(renderer_t *renderer, const render_mesh_batch_t *batch,
                          const render_day_view_t *day)
{
    assert(renderer && batch && batch->pass && batch->mesh && day);
    const render_mesh_program_t *mesh = batch->mesh;
    render_bind_program(renderer, mesh->shader);
    appearance_lighting_t light = batch->pass->appearance->lighting;
    glUniform3f(mesh->weights, light.sun, light.sky, light.local);
    render_scalar(mesh->phase, fmodf(batch->pass->time_s, RENDER_TAU));
    render_forward_bind(renderer, mesh, batch->pass);
    render_shadow_bind(renderer, &mesh->shadow, batch->pass->env.shadow);
    render_bind_lighting(&mesh->lighting, batch->pass, day);
    render_vec3(mesh->sky_ambient, batch->pass->env.sky_ambient);
    render_bind_reflection(renderer, batch);
    render_bind_indirect(mesh, batch->pass->indirect);
    render_bind_planar(renderer, batch);
    render_sampler(mesh->albedo, RENDER_UNIT_ALBEDO);
    /* WebGL checks every sampler. Start on a live unit once per pass. Each map
     * bound below stays live across subsequent draws, even when unused. */
    render_sampler(mesh->normal_map, RENDER_UNIT_ALBEDO);
    render_sampler(mesh->packed_map, RENDER_UNIT_ALBEDO);
    render_sampler(mesh->emissive_map, RENDER_UNIT_ALBEDO);
}

static render_variant_t *render_classify_queue(renderer_t *renderer, const scene_t *scene,
                                               const draw_queue_t *queue)
{
    assert(renderer && scene && queue);
    assert(queue->count <= (size_t)SCENE_MAX_NODES);
    render_variant_t *choice = NULL;
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->visible)
            continue;
        const scene_material_t *material = &scene->nodes[entry->node].material;
        if (texture_is_live(material->normal_map) ||
            texture_is_live(material->metallic_roughness) ||
            texture_is_live(material->emissive_map))
            return NULL;
        render_variant_t *slot = material->ggx ? &renderer->scalar_ggx : &renderer->lambert;
        if (choice && choice != slot)
            return NULL;
        choice = slot;
    }
    return choice;
}

static void render_select_variant(renderer_t *renderer, render_mesh_batch_t *batch,
                                  const draw_queue_t *queue)
{
    assert(renderer && batch && batch->pass && queue);
    const render_pass_t *pass = batch->pass;
    if (!pass->specialize_materials || pass->local_lights.count)
        return;
    render_variant_t *slot = render_classify_queue(renderer, pass->scene, queue);
    if (!slot)
        return;
    render_prepare_variant(renderer, slot);
    if (slot->mesh.shader.program)
        batch->mesh = &slot->mesh;
}

static void render_scene(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t view_proj,
                         const render_day_view_t *day)
{
    assert(renderer && batch && batch->mesh);
    const draw_queue_t *queue = batch->capturing ? &renderer->planar.queue : &renderer->queue;
    assert(queue->count <= (size_t)SCENE_MAX_NODES);
    render_select_variant(renderer, batch, queue);
    renderer->mesh_program = batch->mesh->shader.program;
    render_bind_surfaces(renderer, batch, day);
    batch->previous = NULL;
    batch->uploaded = SIZE_MAX;
    size_t begin = 0;
    if (batch->surface && !batch->capturing && batch->pass->hybrid_reflections)
        begin = render_hybrid_opaque(renderer, batch, view_proj, day);
    for (size_t i = begin; i < queue->count; i++) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->visible)
            continue;
        bool mirror = batch->surface && entry->node == batch->surface->node.slot;
        if (mirror && batch->capturing)
            continue;
        if (mirror)
            render_scalar(batch->mesh->planar_strength, batch->surface->strength);
        render_node(renderer, batch, view_proj, entry);
        if (mirror)
            render_scalar(batch->mesh->planar_strength, 0);
    }
    if (batch->blending) {
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }
}

static void render_snapshot(renderer_t *renderer)
{
    assert(renderer && renderer->planar.snapshot.framebuffer);
    const render_target_t *snapshot = &renderer->planar.snapshot;
    int32_t width = snapshot->width_px;
    int32_t height = snapshot->height_px;
    GLuint draw = renderer->scene_samples ? renderer->msaa.framebuffer :
                                           renderer->scene_target.framebuffer;
    GLint read = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, draw);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, snapshot->framebuffer);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height,
                      GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
}

static void render_bind_snapshot(renderer_t *renderer, const render_mesh_batch_t *batch,
                                 mat4_t view_proj)
{
    assert(renderer && batch && batch->surface);
    const render_target_t *snapshot = &renderer->planar.snapshot;
    render_mat4(renderer->screen_clip, view_proj);
    render_vec3(renderer->plane_normal, batch->surface->normal);
    glUniform2f(renderer->depth_terms, batch->projection.m[MAT_ORDER * RENDER_ROW_Z + RENDER_ROW_Z],
                batch->projection.m[MAT_ORDER * RENDER_TRANSLATION_COL + RENDER_ROW_Z]);
    render_sampler(renderer->screen_color, RENDER_UNIT_SCREEN_COLOR);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_SCREEN_COLOR);
    render_bind_texture(renderer, GL_TEXTURE_2D, snapshot->color);
    render_sampler(renderer->screen_depth, RENDER_UNIT_SCREEN_DEPTH);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_SCREEN_DEPTH);
    render_bind_texture(renderer, GL_TEXTURE_2D, snapshot->depth);
    glActiveTexture(GL_TEXTURE0 + RENDER_UNIT_ALBEDO);
}

static size_t render_hybrid_opaque(renderer_t *renderer, render_mesh_batch_t *batch,
                                   mat4_t view_proj, const render_day_view_t *day)
{
    assert(renderer && batch && batch->surface && !batch->capturing);
    const draw_queue_t *queue = &renderer->queue;
    const draw_entry_t *mirror = NULL;
    size_t i = 0;
    for (; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (!entry->visible)
            continue;
        if (batch->pass->scene->nodes[entry->node].material.blend == SCENE_BLENDED)
            break;
        if (entry->node == batch->surface->node.slot)
            mirror = entry;
        else
            render_node(renderer, batch, view_proj, entry);
    }
    render_snapshot(renderer);
    batch->mesh = &renderer->hybrid_mesh;
    /* The receiver has its own transforms, skin flag and light uniforms. */
    batch->previous = NULL;
    batch->uploaded = SIZE_MAX;
    render_bind_surfaces(renderer, batch, day);
    render_bind_snapshot(renderer, batch, view_proj);
    if (mirror) {
        render_scalar(batch->mesh->planar_strength, batch->surface->strength);
        render_node(renderer, batch, view_proj, mirror);
        render_scalar(batch->mesh->planar_strength, 0);
    }
    return i;
}

static void render_begin_blend(void)
{
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
}

static void render_colliders(renderer_t *renderer, const render_pass_t *pass)
{
    const physics_world_t *physics = pass->physics;

    renderer->line_count = 0;
    if (physics == NULL)
        return;
    assert(physics->count <= (size_t)PHYSICS_MAX_BODIES);
    for (size_t idx = 0; idx < physics->count; idx++) {
        if (physics->bodies[idx].occupied)
            render_body(renderer, pass->scene, &physics->bodies[idx]);
    }
}

static void render_flush_lines(renderer_t *renderer, mat4_t view_proj, vec3_t color)
{
    if (renderer->line_count == 0)
        return;
    glDisable(GL_DEPTH_TEST);
    render_bind_program(renderer, renderer->line);
    render_mat4(renderer->line_mvp, view_proj);
    render_vec3(renderer->line_color, color);
    glBindVertexArray((GLuint)renderer->line_vao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)renderer->line_vbo);
#ifdef NN3D_DRAW_TRACE
    render_trace_begin(renderer, RENDER_TRACE_LINES, renderer->line_vao, NN_REF_NONE);
#endif
    size_t bytes = renderer->line_count * sizeof(render_vert_t);
    render_upload_lines(renderer, renderer->line_verts, bytes, GL_DYNAMIC_DRAW);
    renderer->stats.stream_bytes += bytes;
    glDrawArrays(GL_LINES, 0, (GLsizei)renderer->line_count);
#ifdef NN3D_DRAW_TRACE
    render_trace_end(renderer);
#endif
    renderer->stats.draw_calls++;
    glEnable(GL_DEPTH_TEST);
}

static void render_delete_buffer(uint32_t *name)
{
    if (name == NULL || *name == 0)
        return;
    GLuint gl_name = (GLuint)*name;
    glDeleteBuffers(1, &gl_name);
    *name = 0;
}

static void render_delete_array(uint32_t *name)
{
    if (name == NULL || *name == 0)
        return;
    GLuint gl_name = (GLuint)*name;
    glDeleteVertexArrays(1, &gl_name);
    *name = 0;
}

static mat4_t render_view_rotation(mat4_t view)
{
    mat4_t spin = view;
    size_t column = (size_t)RENDER_TRANSLATION_COL * (size_t)MAT_ORDER;

    spin.m[column + (size_t)RENDER_ROW_X] = 0.0f;
    spin.m[column + (size_t)RENDER_ROW_Y] = 0.0f;
    spin.m[column + (size_t)RENDER_ROW_Z] = 0.0f;
    return spin;
}

static void render_mat4(int32_t location, mat4_t matrix)
{
    if (location < 0)
        return;
    glUniformMatrix4fv((GLint)location, 1, GL_FALSE, matrix.m);
}

static void render_sampler(int32_t location, int32_t unit)
{
    if (location < 0)
        return;
    glUniform1i((GLint)location, (GLint)unit);
}

static void render_vec3(int32_t location, vec3_t value)
{
    if (location < 0)
        return;
    glUniform3f((GLint)location, value.x, value.y, value.z);
}

static void render_scalar(int32_t location, float value)
{
    if (location >= 0)
        glUniform1f((GLint)location, value);
}

static uint64_t render_bind_map(texture_t map, int32_t unit, int32_t sampler, int32_t enabled)
{
    assert(unit > RENDER_UNIT_ALBEDO);
    bool present = texture_is_live(map);
    glUniform1i(enabled, present);
    if (!present)
        return 0;
    render_sampler(sampler, unit);
    texture_bind(map, (uint32_t)unit);
    return 1;
}

static void render_bind_response(const render_mesh_batch_t *batch,
                                 const scene_material_t *material)
{
    assert(batch && batch->mesh && batch->pass && material);
    const render_mesh_program_t *mesh = batch->mesh;
    const appearance_t *view = batch->pass->appearance;
    surface_response_t surface = material->override_surface ? material->surface : view->surface;
    scene_grain_t grain = material->grain;
    glUniform4f(mesh->response, surface.albedo, surface.roughness, surface.dielectric_f0,
                grain.strength);
    if (grain.strength == 0)
        return;
    assert(grain.cell_m > 0 && batch->pass->scene);
    scene_point_t origin = batch->pass->scene->origin;
    double period = (double)grain.cell_m * GLSL_GRAIN_CELLS;
    float x = (float)(remainder(origin.x, period) / grain.cell_m);
    float z = (float)(remainder(origin.z, period) / grain.cell_m);
    glUniform3f(mesh->grain, x, z, 1.0f / grain.cell_m);
}

void render_apply_material(renderer_t *renderer, const render_mesh_batch_t *batch,
                           const scene_material_t *material)
{
    assert(renderer && batch && batch->mesh && batch->pass && material);
    const render_mesh_program_t *mesh = batch->mesh;
    const appearance_t *view = batch->pass->appearance;
    render_bind_response(batch, material);
    if (material->water) {
        vec3_t tint = view->water.tint;
        glUniform4f(mesh->water, tint.x, tint.y, tint.z, view->water.ripple);
    } else {
        glUniform4f(mesh->water, 1, 1, 1, 0);
    }
    render_vec3(mesh->tint, material->tint);
    render_scalar(mesh->fog_density, material->fog_per_m);
    float cutoff = material->blend == SCENE_CUTOUT ? material->cutoff : 0;
    float opacity = material->blend == SCENE_BLENDED ? material->opacity : -1;
    render_scalar(mesh->cutoff, cutoff);
    render_scalar(mesh->opacity, opacity);
    if (mesh->ggx >= 0)
        glUniform1i(mesh->ggx, material->ggx);
    if (!material->ggx)
        return;
    render_scalar(mesh->metallic, material->metallic);
    glUniform4f(mesh->finish, material->roughness, material->clearcoat,
                material->clearcoat_roughness, material->transmission);
    render_scalar(mesh->occlusion_strength, material->occlusion_strength);
    render_scalar(mesh->normal_scale, material->normal_scale);
    vec3_t emission = vec_scale(material->emissive, material->emissive_strength);
    render_vec3(mesh->emissive, emission);
    render_bind_maps(renderer, mesh, material);
}

static void render_bind_maps(renderer_t *renderer, const render_mesh_program_t *mesh,
                             const scene_material_t *material)
{
    assert(renderer && mesh && material);
    if (mesh->has_emissive < 0 && mesh->has_normal < 0 && mesh->has_packed < 0)
        return;
    renderer->stats.texture_binds += render_bind_map(
        material->emissive_map, RENDER_UNIT_EMISSIVE,
        mesh->emissive_map, mesh->has_emissive);
    renderer->stats.texture_binds += render_bind_map(
        material->normal_map, RENDER_UNIT_NORMAL,
        mesh->normal_map, mesh->has_normal);
    renderer->stats.texture_binds += render_bind_map(
        material->metallic_roughness, RENDER_UNIT_PACKED, mesh->packed_map, mesh->has_packed);
}

void render_pack_light(float *out_data, const light_t *light)
{
    assert(out_data != NULL && light != NULL);
    vec3_t energy = vec_scale(light->color, light->intensity);
    bool spot = light->type == LIGHT_SPOT;
    vec3_t axis = spot ? render_spot_axis(light->direction) : vec_zero();
    /* A negative inner cosine marks a point. The outer cosine is unused then. */
    float rows[GLSL_VECTORS_PER_LIGHT * RENDER_VECTOR_FLOATS] = {
        light->position.x, light->position.y, light->position.z, light->range_m,
        energy.x, energy.y, energy.z, spot ? cosf(light->inner_rad) : (float)GLSL_POINT_MARKER,
        axis.x, axis.y, axis.z, spot ? cosf(light->outer_rad) : 0.0f
    };
    memcpy(out_data, rows, sizeof(rows));
}

static vec3_t render_spot_axis(vec3_t direction)
{
    double x = direction.x;
    double y = direction.y;
    double z = direction.z;
    double length = sqrt(x * x + y * y + z * z);
    assert(length > 0 && isfinite(length));
    return vec_make((float)(x / length), (float)(y / length), (float)(z / length));
}

void render_upload_lights(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t world,
                          float radius_m)
{
    assert(batch && batch->mesh && batch->pass);
    const render_pass_t *pass = batch->pass;
    if (pass->clustered_lights)
        return;
    light_list_t list = pass->local_lights;
    assert(list.count != 0 && list.lights != NULL);
    size_t indices[LIGHTS_PER_DRAW] = {0};
    size_t count = light_clusters_select(indices, &renderer->light_clusters, world, radius_m);
    size_t bytes = count * sizeof(indices[0]);
    const render_mesh_program_t *mesh = batch->mesh;
    if (count == batch->uploaded && memcmp(indices, batch->indices, bytes) == 0)
        return;
    if (count != batch->uploaded)
        glUniform1i(mesh->local_count, (GLint)count);
    batch->uploaded = count;
    if (count == 0)
        return;
    memcpy(batch->indices, indices, bytes);
    float data[RENDER_LOCAL_VECTORS * RENDER_VECTOR_FLOATS] = {0};
    for (size_t i = 0; i < count; i++) {
        size_t offset = i * GLSL_VECTORS_PER_LIGHT * RENDER_VECTOR_FLOATS;
        render_pack_light(data + offset, &list.lights[indices[i]]);
    }
    glUniform4fv(mesh->local, (GLsizei)(count * GLSL_VECTORS_PER_LIGHT), data);
}

static mat4_t render_node_matrices(const renderer_t *renderer, const render_mesh_batch_t *batch,
                                   mat4_t view_proj, const draw_entry_t *entry)
{
    assert(renderer && batch && batch->pass && batch->mesh && entry);
    const render_pass_t *pass = batch->pass;
    const render_mesh_program_t *mesh = batch->mesh;
    const draw_entry_t *previous = batch->previous;
    /* A shared model determines all four matrices, but neither the palette nor the
     * local light selection. Even coincident parts can have different radii. */
    bool changed = !previous || memcmp(previous->model.m, entry->model.m, sizeof(entry->model.m));
    mat4_t clip = {0};
    if (changed || entry->mesh.meshlets) {
        bool recorded = !batch->capturing && renderer->queue.recording;
        clip = recorded ? pass->commands->clips[entry->node] : mat_mul(view_proj, entry->model);
    }
    if (changed) {
        float normal[MAT_NORMAL_FLOATS] = {0};
        render_fill_normal(normal, entry->model);
        render_mat4(mesh->model, entry->model);
        render_mat4(mesh->mvp, clip);
        if (pass->env.shadow.strength > 0)
            render_mat4(mesh->shadow.clip, mat_mul(renderer->shadow_clip, entry->model));
        render_mat3(mesh->normal, normal);
    }
    return clip;
}

static void render_node(renderer_t *renderer, render_mesh_batch_t *batch, mat4_t view_proj,
                        const draw_entry_t *entry)
{
    assert(renderer && batch && entry && entry->visible);
    const render_pass_t *pass = batch->pass;
    const scene_t *scene = pass->scene;
    assert(entry->node < scene->count);
    const scene_node_t *node = &scene->nodes[entry->node];
    if (!batch->blending && node->material.blend == SCENE_BLENDED) {
        batch->blending = true;
        render_begin_blend();
    }
    const render_mesh_program_t *mesh = batch->mesh;
    const draw_entry_t *previous = batch->previous;
#ifndef NN3D_NO_INSTANCES
    /* Restore the generic white attribute on the first ordinary mesh after part tints,
     * including when the opaque prefix excludes the hybrid mirror. */
    if (!entry->mesh.part_tints && (!previous || previous->mesh.part_tints))
        glVertexAttrib4f(INSTANCE_SCALE, 1, 1, 1, 1);
#endif
    if (!previous || pass->skin_count) {
        const render_skin_t *skin = render_skin_at(renderer, pass, entry->node);
        render_bind_skin(mesh->skinned, mesh->skin, skin);
    }
    mat4_t clip = render_node_matrices(renderer, batch, view_proj, entry);
    if (pass->local_lights.count != 0)
        render_upload_lights(renderer, batch, entry->model, entry->radius_m);
    render_apply_material(renderer, batch, &node->material);
#ifdef NN3D_DRAW_TRACE
    batch->bindings.kind = batch->capturing ? RENDER_TRACE_MIRROR : RENDER_TRACE_MESH;
    batch->bindings.node = (nn_ref_t){entry->node, node->generation};
#endif
    batch->bindings.repeat = node->detail ? &node->detail->repeat : NULL;
    batch->bindings.time_s = pass->time_s;
    render_surface_t surface = {.texture = node->texture, .clip = &clip};
    render_submit_color(renderer, &batch->bindings, entry->mesh, surface);
    batch->previous = entry;
}

static void render_body(renderer_t *renderer, const scene_t *scene, const physics_body_t *body)
{
    vec3_t center = vec_zero();

    size_t node = NN_NONE;
    if (scene_resolve_ref(scene, &node, body->node) != SCENE_OK)
        return;
    if (scene_world_position(scene, &center, node) != SCENE_OK)
        return;
    if (body->shape == PHYSICS_SHAPE_SPHERE)
        render_sphere(renderer, center, body->radius_m);
    else
        render_box(renderer, center, body->half_m);
}

static void render_fill_normal(float *out_normal, mat4_t model)
{
    if (mat_normal(out_normal, (size_t)MAT_NORMAL_FLOATS, model) != MAT_OK)
        render_identity_normal(out_normal);
}

static void render_mat3(int32_t location, const float *matrix)
{
    if (location < 0)
        return;
    glUniformMatrix3fv((GLint)location, 1, GL_FALSE, matrix);
}

static void render_sphere(renderer_t *renderer, vec3_t center, float radius)
{
    assert(radius > 0.0f);
    render_ring(renderer, center, radius, RENDER_AXIS_X);
    render_ring(renderer, center, radius, RENDER_AXIS_Y);
    render_ring(renderer, center, radius, RENDER_AXIS_Z);
}

static void render_box(renderer_t *renderer, vec3_t center, vec3_t half)
{
    for (size_t edge = 0; edge < (size_t)RENDER_BOX_EDGES; edge++) {
        size_t a = (size_t)RENDER_EDGES[edge][0];
        size_t b = (size_t)RENDER_EDGES[edge][1];

        render_push(renderer, render_box_corner(center, half, a));
        render_push(renderer, render_box_corner(center, half, b));
    }
}

static void render_identity_normal(float *out_normal)
{
    for (size_t idx = 0; idx < (size_t)MAT_NORMAL_FLOATS; idx++)
        out_normal[idx] = 0.0f;
    out_normal[(size_t)RENDER_AXIS_X * (size_t)RENDER_NORMAL_STRIDE + (size_t)RENDER_AXIS_X] = 1.0f;
    out_normal[(size_t)RENDER_AXIS_Y * (size_t)RENDER_NORMAL_STRIDE + (size_t)RENDER_AXIS_Y] = 1.0f;
    out_normal[(size_t)RENDER_AXIS_Z * (size_t)RENDER_NORMAL_STRIDE + (size_t)RENDER_AXIS_Z] = 1.0f;
}

static void render_ring(renderer_t *renderer, vec3_t center, float radius, render_axis_t axis)
{
    for (size_t seg = 0; seg < (size_t)RENDER_CIRCLE_SEGMENTS; seg++) {
        float a0 = RENDER_TAU * (float)seg / (float)RENDER_CIRCLE_SEGMENTS;
        float a1 = RENDER_TAU * (float)(seg + 1) / (float)RENDER_CIRCLE_SEGMENTS;

        render_push(renderer, vec_add(center, render_ring_offset(radius, a0, axis)));
        render_push(renderer, vec_add(center, render_ring_offset(radius, a1, axis)));
    }
}

static void render_push(renderer_t *renderer, vec3_t point)
{
    assert(renderer->line_count < (size_t)RENDER_MAX_LINE_VERTS);
    render_vert_t *vert = &renderer->line_verts[renderer->line_count];
    vert->x = point.x;
    vert->y = point.y;
    vert->z = point.z;
    renderer->line_count += 1;
}

static vec3_t render_box_corner(vec3_t center, vec3_t half, size_t corner)
{
    assert(corner < (size_t)RENDER_BOX_CORNERS);
    vec3_t sign = RENDER_CORNER_SIGNS[corner];
    return vec_add(center, vec_make(sign.x * half.x, sign.y * half.y, sign.z * half.z));
}

static vec3_t render_ring_offset(float radius, float angle, render_axis_t axis)
{
    float along = cosf(angle) * radius;
    float across = sinf(angle) * radius;

    if (axis == RENDER_AXIS_X)
        return vec_make(0.0f, along, across);
    if (axis == RENDER_AXIS_Y)
        return vec_make(along, 0.0f, across);
    return vec_make(along, across, 0.0f);
}
