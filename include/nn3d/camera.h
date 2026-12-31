#ifndef NN_CAMERA_H
#define NN_CAMERA_H

#include <stdint.h>

#include "nn3d/ease.h"
#include "nn3d/physics.h"
#include "nn3d/scene.h"

typedef enum {
    CAMERA_OK = 0,
    CAMERA_ERR_ARG = -1,
    CAMERA_ERR_SCENE = -2,
    CAMERA_ERR_DEGENERATE = -3
} camera_status_t;

enum { CAMERA_FORECAST_VIEWS = 2 };

/* One zero-initialized history per camera. Reset to zero on an explicit camera cut.
 * Read only the first count view matrices. They never replace the displayed view. */
typedef struct {
    mat4_t previous;
    uint64_t last_ns;
    bool primed;
    mat4_t views[CAMERA_FORECAST_VIEWS];
    size_t count;
} camera_forecast_t;

/* Vertical field of view and the clip planes. */
typedef struct {
    float fov_y_rad;
    float near_m;
    float far_m;
} camera_lens_t;

/* The chase arm. distance_m is the horizontal arm length at boom 0.
 * height_m lifts the arm's root and look_height_m the point it aims at.
 * boom_per_px turns look pixels into boom radians inside the two limits.
 * Yaw settings are optional, finite and nonnegative. A moving target at or above
 * recentre_min_mps returns the orbit towards zero at recentre_rad_s. */
typedef struct {
    float distance_m;
    float height_m;
    float look_height_m;
    float boom_min_rad;
    float boom_max_rad;
    float boom_per_px;
    float clearance_m;  /* Inflates obstacles along the boom. */
    float min_length_m; /* Fallback eye distance when a body already overlaps the target. */
    size_t terrain_samples;
    float extension_s; /* Seconds to extend a full boom. Zero restores it instantly. */
    float yaw_per_px; /* Radians per horizontal look pixel. Zero disables yaw input. */
    float recentre_rad_s; /* Zero holds the selected yaw even while travelling. */
    float recentre_min_mps; /* Planar speed threshold in metres per second. */
} camera_chase_t;

/* All settings are optional and nonnegative. Zero disables the corresponding effect.
 * motion_scale in [0,1] controls only shake and field of view. Trauma takes decay_s
 * seconds to fall from one to zero. shake_rad bounds each axis, shake_m the lateral
 * displacement. Lead uses planar speed and is capped before spring smoothing.
 * At full_speed_mps the lens widens by speed_fov_rad, with the given half-life. */
typedef struct {
    float motion_scale;
    float decay_s;
    float shake_hz;
    float shake_rad;
    float shake_m;
    uint32_t seed;
    float lead_s;
    float lead_max_m;
    float lead_hz;
    float follow_hz;
    float speed_fov_rad;
    float full_speed_mps;
    float fov_half_life_s;
} camera_motion_cfg_t;

typedef struct {
    camera_lens_t lens;
    camera_chase_t chase;
    camera_motion_cfg_t motion;
} camera_cfg_t;

/* Presentation history. Lead and height use world coordinates. Noise phase is in cycles. */
typedef struct {
    bool sampled;
    vec3_t previous_m;
    ease_spring_vec_t lead;
    ease_spring_t height;
    float fov_rad;
    double trauma;
    double phase;
    vec3_t angles_rad;
    float shift_m;
} camera_motion_t;

/* follow.slot is NN_NONE when the camera node is driven on its own.
 * boom_rad lifts the chase arm and stays inside the chase limits.
 * yaw_rad orbits the arm about the follow node's local Y axis in [-pi, pi]. */
typedef struct {
    camera_cfg_t cfg;
    nn_ref_t node;
    nn_ref_t follow;
    float boom_rad;
    float extension; /* Last successful eye distance as a fraction of the full boom. */
    camera_motion_t motion;
    float yaw_rad;
    bool flight_wide; /* Initially close. Set true to start with the wide arm. */
} camera_t;

/* A flight arm sits behind the target and above it in its unbanked frame. */
typedef struct {
    float distance_m;
    float height_m;
} camera_arm_t;

typedef struct {
    camera_arm_t close_arm;
    camera_arm_t wide_arm;
    float speed_s; /* Extra distance per unit of absolute speed. */
    float lead_m; /* Forward offset of the point to aim at. */
    float look_height_m; /* Offset along the unbanked up axis. */
    float floor_m; /* Minimum world Y of the eye. */
} camera_flight_cfg_t;

/* Target world pose using scene Euler conventions. Roll never tilts the horizon. */
typedef struct {
    vec3_t position_m;
    vec3_t euler_rad;
    float speed_mps;
    bool toggle; /* A single press edge, consumed on a successful update. */
} camera_flight_t;

/* Optional collision sources. World matrices must be current. */
typedef struct {
    const terrain_t *terrain;
    const physics_world_t *world;
} camera_obstacles_t;

/* Chase offset in the follow node's local frame. +Z sits behind local -Z.
 * Check: boom 0 returns (0, height_m, distance_m). */
vec3_t camera_boom(float boom_rad, float distance_m, float height_m);

/* Pitch/yaw/roll whose TRS forward matches forward. Positive pitch looks up. */
vec3_t camera_euler_from_forward(vec3_t forward);

/* Stores the configuration with the boom at its minimum. Both reference
 * slots start at NN_NONE. Fails with CAMERA_ERR_ARG on NULL, a lens whose planes or
 * field of view are not positive and ordered, reversed boom limits, negative clearance,
 * nonpositive minimum length, zero terrain samples or invalid yaw or motion settings. */
camera_status_t camera_init(camera_t *camera, camera_cfg_t cfg);

/* Parents camera_node to follow and switches it to a manual local matrix.
 * Reattach after teleporting the target to clear the previous position and filters.
 * Fails with CAMERA_ERR_ARG on NULL. Fails with CAMERA_ERR_SCENE on a bad link. */
camera_status_t camera_attach(camera_t *camera, scene_t *scene, size_t camera_node, size_t follow);

/* Copies the camera world pose into a free root TRS node.
 * scene_update must already have run this frame. */
camera_status_t camera_detach(camera_t *camera, scene_t *scene);

/* Set a free root camera's manual pose before scene_update. The arm follows pitch
 * and yaw, independently of the attached chase filters and obstacle queries.
 * Distances must be positive, speed_s and lead_m nonnegative, and all inputs finite.
 * Failure leaves the camera and preset unchanged. */
camera_status_t camera_step_flight(camera_t *camera, scene_t *scene, camera_flight_cfg_t cfg,
                                   camera_flight_t target);

/* Adds mouse pixels into the chase boom. Positive pixels raise the boom. */
camera_status_t camera_add_boom(camera_t *camera, float delta_px);

/* Positive pixels turn the view right by decreasing the chase yaw. The next chase
 * update applies the offset. NULL or nonfinite input returns CAMERA_ERR_ARG. */
camera_status_t camera_add_yaw(camera_t *camera, float delta_px);

/* Adds a finite nonnegative amount, saturating at one. Attach and detach reset motion. */
camera_status_t camera_add_trauma(camera_t *camera, float amount);

/* Writes the chase local matrix. No-op while detached. */
camera_status_t camera_update(camera_t *camera, scene_t *scene);

/* Updates a chase camera against optional terrain and root-body obstacles. The scene's
 * world matrices must be current. The followed body is excluded. No-op in free flight. */
camera_status_t camera_update_obstructed(camera_t *camera, scene_t *scene,
                                         const terrain_t *terrain, const physics_world_t *world);

/* Retracts immediately to the safe distance. Extends by elapsed_s / extension_s per frame.
 * Terrain can shorten the eye distance below min_length_m. A target at or below terrain
 * clearance has no safe segment: the eye stays on the target with the nominal look direction.
 * Supply frame time. Lead, lens and yaw recentring use the dynamic body's planar velocity when
 * available in the supplied world. Otherwise they use world displacement after the
 * first position sample. Pass the physics world for fixed-step followers. Between
 * steps a displacement estimate can see a stationary target at high display rates.
 * A zero duration samples obstacles and clears disabled effects
 * without advancing the filters. Use it to prime a freshly attached camera.
 * Applied motion uses immediate local TRS. An unmodified pose keeps the manual matrix.
 * Invalid elapsed time returns CAMERA_ERR_ARG. */
camera_status_t camera_step_chase(camera_t *camera, scene_t *scene, camera_obstacles_t obstacles,
                                  float elapsed_s);

/* After scene_interpolate, shorten the displayed boom if the interpolated target or
 * obstacles require it. Updates presentation matrices without advancing camera recovery
 * or changing the simulation. When enabled, recheck the lateral offset and preserve
 * the filtered world height relative to the displayed target. No-op in free flight. */
camera_status_t camera_clamp_chase(const camera_t *camera, scene_t *presentation,
                                   camera_obstacles_t obstacles);

/* View matrix from the camera node's world pose. */
camera_status_t camera_view(const camera_t *camera, const scene_t *scene, mat4_t *out_view);

/* Write the current view frustum, including the speed-dependent field of view.
 * Both pointers are required. Invalid aspect or NULL returns CAMERA_ERR_ARG. */
camera_status_t camera_frustum(const camera_t *camera, mat_perspective_t *out, float aspect);

/* Perspective from the camera frustum. Fails with CAMERA_ERR_ARG on a bad aspect. */
camera_status_t camera_projection(const camera_t *camera, mat4_t *out_projection, float aspect);

/* Extrapolate a rigid world pose at half and full horizon (0, 0.5] seconds.
 * First, stationary, discontinuous or non-increasing samples give no views.
 * Requires a borrowed history. Invalid pose or horizon drops history with CAMERA_ERR_ARG.
 * A non-invertible predicted pose returns CAMERA_ERR_DEGENERATE with no views. */
camera_status_t camera_forecast(camera_forecast_t *path, mat4_t world, uint64_t now_ns,
                                float horizon_s);

#endif /* NN_CAMERA_H */
