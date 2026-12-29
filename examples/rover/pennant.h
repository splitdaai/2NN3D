#ifndef ROVER_PENNANT_H
#define ROVER_PENNANT_H

#include "nn3d/gltf.h"
#include "nn3d/render.h"

enum { PENNANT_JOINTS = 2 };

typedef enum {
    PENNANT_OK = 0,
    PENNANT_ERR_ARG = -1,
    PENNANT_ERR_ASSET = -2,
    PENNANT_ERR_UPLOAD = -3,
    PENNANT_ERR_SCENE = -4,
    PENNANT_ERR_POSE = -5,
    PENNANT_ERR_CAPACITY = -6
} pennant_status_t;

/* Both clips belong to the asset. The fade owns a snapshot in source. Distances
 * track the pose's current, outgoing and incoming offsets relative to base. */
typedef struct {
    gltf_asset_t *asset;
    gltf_gpu_t *gpu;
    anim_player_t player;
    anim_transition_t fade;
    anim_local_t source[PENNANT_JOINTS];
    anim_local_t previous[PENNANT_JOINTS];
    anim_local_t current[PENNANT_JOINTS];
    vec3_t base;
    float offset_m;
    float source_m;
    float travel_m;
    mat4_t matrices[PENNANT_JOINTS];
    render_skin_t skin;
    bool visible;
#ifdef NN3D_ROVER_PENNANT_CROWD
    crowd_t *line;
    float line_frame;
    float line_delta;
#endif
} pennant_t;

#ifdef NN3D_ROVER_PENNANT_CROWD
/* Borrow the original skinned upload for staggered flags beside the starting lane. */
pennant_status_t pennant_add_line(pennant_t *flag, const scene_t *scene, const terrain_t *ground);
#endif

/* Load on first use, then toggle visibility. Pass a zero-initialized flag and live scene.
 * A full scene leaves the flag unloaded. Release the flag when discarding its scene. */
pennant_status_t pennant_toggle(pennant_t *flag, scene_t *scene, const char *path, vec3_t base);

/* Switch between sway and gust, interrupting any active fade. Hidden flags stay paused. */
pennant_status_t pennant_gust(pennant_t *flag);

/* Apply the visible flag's extracted travel to its node once per fixed step. */
pennant_status_t pennant_step(pennant_t *flag, scene_t *scene, float dt_s);

/* Attach the interpolated palette to the rover pass. Neither endpoint changes. */
pennant_status_t pennant_present(pennant_t *flag, render_pass_t *pass, float alpha);

/* Release both the GPU upload and the CPU asset while the context is current. */
void pennant_deinit(pennant_t *flag);

#endif /* ROVER_PENNANT_H */
