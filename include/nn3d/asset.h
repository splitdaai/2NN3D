#ifndef NN_ASSET_H
#define NN_ASSET_H
#include "nn3d/pipeline.h"
typedef enum {
    ASSET_OK,
    ASSET_INVALID,
    ASSET_UNSUPPORTED,
    ASSET_CAPACITY,
    ASSET_IO,
    ASSET_MEMORY
} asset_status_t;
typedef struct {
    unsigned char *pixels;
    int w, h;
} asset_image_t;
typedef struct {
    size_t node;
    mesh_cpu_t mesh;
    pipe_extra_t *extra;
    pipe_surface_t surface;
    vec3_t color;
    asset_image_t maps[PIPE_MAPS];
} asset_part_t;
typedef struct {
    vec3_t pos, scale;
    quat_t rot;
} asset_pose_t;
typedef struct {
    struct cgltf_data *data;
    asset_part_t *parts;
    size_t part_count, node_count, clips;
    size_t order[PIPE_JOINTS], parents[PIPE_JOINTS];
    mat4_t world[PIPE_JOINTS];
} asset_t;
asset_status_t asset_create(asset_t **out, const char *path);
void asset_destroy(asset_t *a);
asset_status_t asset_attach(asset_t *a, scene_t *s, size_t parent, size_t *slots, size_t *needed);
float asset_duration(const asset_t *a, size_t clip);
bool asset_sample(const asset_t *a, size_t clip, float time, bool loop, asset_pose_t *pose);
void asset_mix(asset_pose_t *out, const asset_pose_t *a, const asset_pose_t *b, size_t n,
               float weight);
float asset_fade(float elapsed, float duration);
vec3_t asset_extract(asset_pose_t previous, asset_pose_t *current);
void asset_update(asset_t *a, const asset_pose_t *pose);
size_t asset_palette(const asset_t *a, size_t part, mat4_t *bones);
#endif
