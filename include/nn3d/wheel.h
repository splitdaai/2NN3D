#ifndef NN_WHEEL_H
#define NN_WHEEL_H

#include "nn3d/scene.h"
#include "nn3d/terrain.h"

enum { WHEEL_MAX_COUNT = 16 };

typedef enum {
    WHEEL_OK = 0,
    WHEEL_ERR_ARG,
    WHEEL_ERR_SCENE,
    WHEEL_ERR_TERRAIN
} wheel_status_t;

typedef struct {
    nn_ref_t node; /* Distinct direct TRS child of the body. Neutral axle along X. */
    vec3_t hub_m;  /* Neutral hub in body space, X measured from the centre line. */
    float radius_m;
    float travel_m; /* Maximum displacement either way along local Y. */
    bool steers;
} wheel_cfg_t;

typedef struct {
    nn_ref_t anchor; /* Upright movement root. Supplies position and yaw only. */
    nn_ref_t body;   /* Direct visual child of anchor. Both use TRS and unit scale. */
    float wheelbase_m;
    float pitch_limit_rad; /* Absolute limits in [0, pi/2). Zero locks that axis. */
    float roll_limit_rad;
    size_t count; /* 1 through WHEEL_MAX_COUNT. */
    wheel_cfg_t wheels[WHEEL_MAX_COUNT];
} wheel_rig_t;

typedef struct {
    float steer_rad;  /* Centre steer in (-pi/2, pi/2). Positive turns left. */
    float distance_m; /* Signed total since reset. Positive rolls forward (-Z). */
    bool airborne;    /* Use neutral body and hub positions instead of ground contact. */
} wheel_motion_t;

/* After moving the anchor in a fixed step, fit the visual body and wheel poses to
 * the terrain triangles. The body stays centred over the anchor. Its lift balances
 * the hubs, then each suspension absorbs its residual up to the configured travel.
 * Set airborne when unsupported. The body then follows the root at local identity
 * and the wheels still turn and spin. Use neutral pivots with no baked rotation.
 * Only body and wheel positions and rotations change. Replay with the same anchor
 * and motion to reconstruct the pose. Invalid inputs leave the scene untouched. */
wheel_status_t wheel_rig_step(scene_t *scene, const terrain_t *terrain,
                              const wheel_rig_t *rig, wheel_motion_t motion);

/* Refit after restoring the anchor at spawn or rollback. Replace both interpolation
 * endpoints of the fitted channels. The caller owns the anchor's own history. */
wheel_status_t wheel_rig_reset(scene_t *scene, const terrain_t *terrain,
                               const wheel_rig_t *rig, wheel_motion_t motion);

#endif /* NN_WHEEL_H */
