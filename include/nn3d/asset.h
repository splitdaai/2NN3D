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
    /* Pose indices are dense and parent-first. order[i] is the glTF node index. */
    size_t order[PIPE_JOINTS], parents[PIPE_JOINTS];
    bool joint[PIPE_JOINTS];
    mat4_t world[PIPE_JOINTS];
} asset_t;
/* Uses the default scene, then the first scene, or all roots if scenes are absent.
   Keeps glTF's +Y up and right-handed axes. Model +Z faces against camera -Z. */
asset_status_t asset_create(asset_t **out, const char *path);
void asset_destroy(asset_t *a);
/* Attach the rest hierarchy. Joints consume no slots. Provide part_count slots.
   On ASSET_CAPACITY, needed reports all required slots and the scene is unchanged. */
asset_status_t asset_attach(asset_t *a, scene_t *s, size_t parent, size_t *slots, size_t *needed);
float asset_duration(const asset_t *a, size_t clip);
/* Sample into node_count local poses at time in seconds. Matrix nodes retain their
   authored matrix in asset_update. Blend successive fixed-step poses for rendering. */
bool asset_sample(const asset_t *a, size_t clip, float time, bool loop, asset_pose_t *pose);
void asset_mix(asset_pose_t *out, const asset_pose_t *a, const asset_pose_t *b, size_t n,
               float weight);
float asset_fade(float elapsed, float duration);
/* Remove planar position and yaw, returning (dx, yaw radians, dz). Use only with
   two unstripped samples from the same cycle, without intervening full turns. */
vec3_t asset_extract(asset_pose_t previous, asset_pose_t *current);
/* Pass unwrapped playhead times in seconds, e.g. 0.99 -> 1.01 across a 1 s loop.
   Samples current into pose and removes planar motion from the given TRS node.
   Returns the displacement in parent space, including reverse and whole cycles.
   Yaw follows the shortest turn between each pair of authored rotation keys. */
bool asset_sample_motion(const asset_t *a, size_t clip, size_t root, float previous, float current,
                         bool loop, asset_pose_t *pose, vec3_t *delta);
void asset_update(asset_t *a, const asset_pose_t *pose);
size_t asset_palette(const asset_t *a, size_t part, mat4_t *bones);
#endif
