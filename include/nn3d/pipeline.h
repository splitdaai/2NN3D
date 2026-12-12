#ifndef NN_PIPELINE_H
#define NN_PIPELINE_H
#include "nn3d/render.h"
#include "nn3d/terrain.h"

enum { PIPE_LEVELS = 4, PIPE_JOINTS = 128, PIPE_MAPS = 4 };
typedef enum { PIPE_OPAQUE, PIPE_CUTOUT, PIPE_BLEND } pipe_blend_t;
typedef enum { PIPE_ACES, PIPE_NONE, PIPE_AGX } pipe_curve_t;
typedef struct {
    float x, y, z, w;
} pipe_vec4_t;
typedef struct {
    pipe_vec4_t tangent, joint, weight;
} pipe_extra_t;
typedef struct {
    pipe_blend_t blend;
    float opacity, cutoff, metallic, roughness, emissive_strength;
    vec3_t emission;
    bool pbr, no_shadow;
    texture_t packed, normal, emissive;
} pipe_surface_t;
typedef struct {
    pipe_surface_t surface;
    float max_distance, min_pixels;
    mesh_t lod[PIPE_LEVELS - 1];
    float threshold[PIPE_LEVELS - 1];
    unsigned count, level;
    const mat4_t *bones;
    size_t bone_count;
    float animated_radius;
} pipe_item_t;
typedef struct {
    size_t slot;
    uint32_t texture, mesh;
    float depth;
    bool blend;
} pipe_key_t;
typedef struct {
    vec3_t position;
    float yaw, scale;
    vec3_t tint;
} pipe_instance_t;
typedef struct {
    vec3_t center;
    float radius;
    size_t first, count;
} pipe_cell_t;
typedef struct {
    unsigned seed, side, cell_side;
    float width, min_gap, min_height, max_height, min_up, max_up;
    const vec3_t *exclusions;
    size_t exclusion_count;
    float exclusion_radius;
} pipe_scatter_t;
typedef struct {
    mesh_t mesh;
    texture_t texture;
    const pipe_instance_t *instances;
    size_t count;
    const pipe_cell_t *cells;
    size_t cell_count;
    float distance;
    /* Zero streams every draw. Use a unique new value when static contents change. */
    uint64_t revision;
} pipe_batch_t;
typedef struct pipe_gpu pipe_gpu_t;
typedef struct pipeline {
    pipe_gpu_t *gpu;
    pipe_item_t items[SCENE_MAX_NODES];
    const pipe_batch_t *batches;
    size_t batch_count;
    size_t instances, cells, binds;
    float wind_time, wind_strength;
    vec3_t wind_dir, sun, sky;
    float exposure, intensity;
    bool hdr, force_ldr, filtered, dither, float_target;
    pipe_curve_t curve;
} pipeline_t;

float pipe_linear(float srgb);
float pipe_srgb(float linear);
float pipe_pixels(float radius, float depth, float focal_px);
unsigned pipe_lod(pipe_item_t *item, float pixels);
void pipe_sort(pipe_key_t *keys, size_t count);
bool pipe_visible(mat4_t vp, vec3_t eye, vec3_t center, float radius, float limit);
bool pipe_scatter(const terrain_t *terrain, pipe_scatter_t cfg, pipe_instance_t *out,
                  size_t capacity, pipe_cell_t *cells, size_t capacity_cells, size_t *written,
                  size_t *groups);
bool pipe_tangents(const mesh_cpu_t *mesh, pipe_extra_t *extra);
bool pipe_upload(mesh_t *out, const mesh_cpu_t *mesh, const pipe_extra_t *extra);
texture_t pipe_texture(const unsigned char *rgba, int width, int height, bool srgb);
render_status_t pipeline_init(pipeline_t *p);
void pipeline_deinit(pipeline_t *p);
render_status_t pipeline_draw(renderer_t *r, const render_pass_t *pass, pipeline_t *p);
#endif
