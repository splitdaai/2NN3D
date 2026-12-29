#ifndef NN_PHYSICS_H
#define NN_PHYSICS_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nn3d/scene.h"
#include "nn3d/terrain.h"

/* Body capacity. Define NN3D_PHYSICS_MAX_BODIES for the whole build to resize. */
#ifndef NN3D_PHYSICS_MAX_BODIES
#define NN3D_PHYSICS_MAX_BODIES 32
#endif

enum {
    PHYSICS_MAX_BODIES = NN3D_PHYSICS_MAX_BODIES,
    PHYSICS_MAX_EVENTS = PHYSICS_MAX_BODIES,
    PHYSICS_WORD_BITS = sizeof(uint32_t) * CHAR_BIT,
    PHYSICS_PAIR_WORDS = 1 + (PHYSICS_MAX_BODIES - 1) / PHYSICS_WORD_BITS
};

typedef enum {
    PHYSICS_OK = 0,
    PHYSICS_ERR_ARG = -1,
    PHYSICS_ERR_FULL = -2,
    PHYSICS_ERR_BOUNDS = -3,
    PHYSICS_ERR_SCENE = -4,
    PHYSICS_ERR_STALE = -5,
    PHYSICS_ERR_GENERATIONS = -6
} physics_status_t;

typedef enum {
    PHYSICS_SHAPE_SPHERE = 0,
    PHYSICS_SHAPE_AABB = 1
} physics_shape_t;

typedef enum {
    PHYSICS_CONTACT,
    PHYSICS_TRIGGER_BEGIN,
    PHYSICS_TRIGGER_END
} physics_event_kind_t;

/* For solid pairs the normal points from a to b. For terrain, a is the body,
 * b is NN_REF_NONE and the normal points out of the ground, straight up if
 * the solver uses a vertical response on a steep slope. approach_mps is the
 * nonnegative closing speed along that normal before the first response.
 * For trigger transitions a is a trigger, normal and approach_mps are zero. */
typedef struct {
    physics_event_kind_t kind;
    nn_ref_t a;
    nn_ref_t b;
    vec3_t normal;
    float approach_mps;
} physics_event_t;

/* Read events[0..count) after a successful step. The first PHYSICS_MAX_EVENTS
 * win in solver order, including resting contacts. Check overflow before assuming
 * an impact or transition was absent. Dropped events never alter solver response. */
typedef struct {
    physics_event_t events[PHYSICS_MAX_EVENTS];
    size_t count;
    bool overflow;
    size_t pair_tests; /* Solid narrow-phase tests across all solver passes. */
} physics_report_t;

/* Optional per-step movement requests, cleared by physics_step. A zero gravity
 * scale means ordinary gravity. walkable_y is the minimum support normal Y.
 * A positive landing_mps requests one lift on the next landing this step. */
typedef struct {
    float gravity_scale;
    float walkable_y;
    float snap_m;
    float step_height_m;
    float landing_mps;
    bool own_friction;
    bool follow_ground;
} physics_motion_t;

/* Closed rectangle in world metres. The vertical axis stays free. */
typedef struct {
    float min_x;
    float max_x;
    float min_z;
    float max_z;
} physics_bounds_t;

/* Point limits for kinematic motion. Vertical restitution ranges from 0 to 1. */
typedef struct {
    physics_bounds_t horizontal;
    float min_y;
    float max_y;
    float restitution;
} physics_volume_t;

/* Yaw zero faces -Z, positive yaw turns left. Positive pitch raises the nose.
 * Signed forward speed and independent vertical speed both contribute to climb. */
typedef struct {
    vec3_t position;
    float yaw_rad;
    float pitch_rad;
    float speed_mps;
    float vertical_mps;
} physics_kinematic_t;

/* node is a scene root. inverse_mass is 0 for a static body.
 * The centre follows the root's active translation (TRS or manual matrix).
 * Radii and axis-aligned half extents are world distances, independent of rotation and scale.
 * max_horizontal_mps is 0 when horizontal speed is unlimited.
 * on_ground is set by the last step. */
typedef struct {
    nn_ref_t node;
    physics_shape_t shape;
    float radius_m;
    vec3_t half_m;
    vec3_t velocity_mps;
    vec3_t accel_mps2;
    float inverse_mass;
    float restitution;
    float friction;
    float max_horizontal_mps;
    uint64_t generation; /* Unique for the lifetime of this allocation. */
    bool occupied;
    bool on_ground;
    vec3_t ground_normal; /* Zero away from terrain or a support. */
    bool landing_jump; /* The last step spent a queued landing impulse. */
    physics_motion_t motion;
    bool trigger; /* May change between steps. */
    /* Internal. Solid rows deduplicate this step. Trigger rows persist between steps. */
    bool was_trigger;
    bool bounded; /* Group flags to avoid trailing padding in prediction checkpoints. */
    uint32_t pairs[PHYSICS_PAIR_WORDS];
    physics_bounds_t centre_bounds; /* Internal. Inset by the collider's half extents. */
} physics_body_t;

typedef struct {
    scene_t *scene;
    physics_body_t bodies[PHYSICS_MAX_BODIES];
    size_t count; /* Slot iteration limit. Includes vacant slots. */
    vec3_t gravity_mps2;
    physics_report_t report;
} physics_world_t;

typedef struct {
    size_t node;
    physics_shape_t shape;
    float radius_m;
    vec3_t half_m;
    float inverse_mass;
    float restitution;
    float friction;
    float max_horizontal_mps;
    bool trigger; /* Integrates normally but never pushes, bounces or grounds a body. */
} physics_desc_t;

/* Finite world-space segment from start to start + delta. Inflates colliders by clearance_m.
 * Set ignore_node to NN_NONE to include every node. The default includes trigger
 * volumes. Set ignore_triggers for a solid-only query such as a camera obstruction. */
typedef struct {
    vec3_t start;
    vec3_t delta;
    float clearance_m;
    size_t ignore_node;
    bool ignore_triggers;
} physics_ray_t;

typedef struct {
    nn_ref_t body;
    float fraction;
    vec3_t point;
    vec3_t normal;
} physics_segment_hit_t;

typedef struct {
    vec3_t center;
    float radius_m;
    size_t ignore_node; /* NN_NONE includes all nodes. */
} physics_sphere_t;

/* Caller-owned result buffer. count includes every match, even if the buffer fills. */
typedef struct {
    nn_ref_t *bodies;
    size_t capacity;
    size_t count;
} physics_overlaps_t;

/* The simulation owns the world. Supply disjoint caller-owned scratch storage.
 * Its contents after a step are unspecified. Terrain is optional. */
typedef struct {
    physics_world_t *scratch;
    const terrain_t *terrain;
} physics_step_context_t;

typedef struct {
    nn_ref_t ref;
    vec3_t center;
    vec3_t half_m;
    float radius_m;
    physics_shape_t shape;
    bool trigger;
} physics_collider_t;

typedef struct {
    physics_collider_t colliders[PHYSICS_MAX_BODIES];
    size_t count;
} physics_frame_t;

/* Supply cap + 1 frames for a rewind limit of cap ticks. Ticks are the server's
 * extended fixed-step clock. The server converts a client's replica delay to a
 * whole tick before querying. Reset the history when replacing the world.
 * A zero count means empty. Otherwise frames[latest] holds tick, with count - 1
 * consecutive older ticks behind it in circular order. */
typedef struct {
    physics_frame_t *frames;
    size_t capacity;
    size_t count;
    size_t latest;
    uint64_t tick;
} physics_history_t;

typedef struct {
    uint64_t tick; /* Requested server tick. */
    nn_ref_t ignore; /* Exact body lifetime, or NN_REF_NONE. */
    uint64_t sampled; /* Output. Actual tick after clamping. */
} physics_rewind_t;

/* Writes the earliest hit fraction in [0,1], or one when clear. Returns exactly zero when
 * the start lies inside an included inflated collider. Scene matrices must be current. */
physics_status_t physics_cast_segment(float *out_fraction, const physics_world_t *world,
                                      physics_ray_t ray);

/* Same cast with the closest body, world point on the inflated shape and unit normal.
 * A miss returns NN_REF_NONE and fraction one. An endpoint hit has a valid reference.
 * Ties use the lowest body slot. For starts inside, the normal opposes travel
 * (world up for a stationary segment). Errors leave the result unchanged. */
physics_status_t physics_cast_segment_hit(physics_segment_hit_t *out, const physics_world_t *world,
                                          physics_ray_t ray);

/* Lists bodies touching the closed sphere, including triggers, in slot order.
 * Scene matrices must be current. Writes at most capacity references and sets count
 * to the total number found. PHYSICS_ERR_FULL reports truncation, including a size probe
 * with NULL and zero capacity. Other errors leave both outputs unchanged. */
physics_status_t physics_overlap_sphere(physics_overlaps_t *out, const physics_world_t *world,
                                        physics_sphere_t sphere);

/* Borrows scene. Sets gravity to the module default. */
physics_status_t physics_init(physics_world_t *world, scene_t *scene);

/* Captures a live scene node for a new body. A vacant node returns PHYSICS_ERR_SCENE.
 * Scene nodes must be roots at simulation time. An exhausted generation sequence returns
 * PHYSICS_ERR_GENERATIONS, distinct from a full body array. */
physics_status_t physics_add(physics_world_t *world, size_t *out_body, physics_desc_t desc);

/* Captures a live body for later use. Both pointers are required. */
physics_status_t physics_capture_ref(const physics_world_t *world, nn_ref_t *out, size_t body);

/* Resolves a captured reference for immediate use. Both pointers are required.
 * A removed or replaced body returns PHYSICS_ERR_STALE. An invalid slot or zero generation returns
 * PHYSICS_ERR_BOUNDS. Failure leaves the output unchanged. */
physics_status_t physics_resolve_ref(const physics_world_t *world, size_t *out, nn_ref_t ref);

/* Releases one body slot. The scene node survives. Removal forgets trigger pairs
 * without an end event. The last report is unchanged. Returns PHYSICS_ERR_BOUNDS
 * for a vacant or unknown slot. Use physics_capture_ref for references kept across edits. */
physics_status_t physics_remove(physics_world_t *world, size_t body);

/* Replaces the acceleration consumed by the next step. */
physics_status_t physics_set_accel(physics_world_t *world, size_t body, vec3_t accel_mps2);

/* Replaces the velocity. */
physics_status_t physics_set_velocity(physics_world_t *world, size_t body, vec3_t velocity_mps);

/* Copy an optional XZ bound for one dynamic body. NULL clears it. New bodies have none.
 * The whole sphere or box must fit. Static bodies, nonfinite limits and impossible fits
 * return PHYSICS_ERR_ARG without replacing an existing bound. Both step functions move
 * outside bodies inside before integration and remove only outward velocity at each edge.
 * Bounds follow the body through local checkpoints and produce no contact events. */
physics_status_t physics_set_bounds(physics_world_t *world, size_t body,
                                    const physics_bounds_t *bounds);

/* After a kinematic step from inside the volume, clamp overshoot and reflect yaw at
 * each crossed side. At the floor or ceiling, reverse outward pitch motion and damp
 * only outward vertical speed. Touching a face exactly does not bounce. No world needed.
 * NULL, nonfinite input, inverted limits, pitch outside +/- pi/2 or restitution outside
 * [0, 1] returns PHYSICS_ERR_ARG without changing motion. */
physics_status_t physics_rebound(physics_kinematic_t *motion, const physics_volume_t *volume);

/* Copies the velocity. */
physics_status_t physics_velocity(const physics_world_t *world, vec3_t *out_velocity, size_t body);

/* Copies the ground flag from the last step. */
physics_status_t physics_grounded(const physics_world_t *world, bool *out_grounded, size_t body);

/* Integrates and solves body pairs. Dynamic bodies use the mesh height below their
 * centre, including after pair separation. Static bodies keep their placed positions.
 * A NULL terrain skips the heightfield. Bodies must be scene roots.
 * Writes local positions back to those roots. Replaces world->report with one
 * event per solid contact and trigger transitions at the final poses. Trigger
 * overlap requires penetration. No swept collision test is performed.
 * When changing flags, a pair stays tracked if it still has a trigger. Disabling the
 * last trigger forgets the overlap without an end event, as removal does. */
physics_status_t physics_step(physics_world_t *world, const terrain_t *terrain, float dt_s);

/* Re-step one live, dynamic non-trigger body against fixed peers. Only that body's
 * root and state change. Live reports and trigger transitions stay untouched.
 * Call scene_update before a query. */
physics_status_t physics_step_single(physics_world_t *world, nn_ref_t ref,
                                     physics_step_context_t context, float dt_s);

/* Borrow nonempty writable storage for the life of the history. */
physics_status_t physics_history_init(physics_history_t *history, physics_frame_t *frames,
                                      size_t capacity);

/* Capture consecutive ticks after scene_update. Stale or invalid poses fail without
 * evicting the oldest available tick. The first tick can have any value. */
physics_status_t physics_history_record(physics_history_t *history, const physics_world_t *world,
                                        uint64_t tick);

/* Clamp older requests to the oldest available tick. Reject future ticks.
 * Set ray.ignore_node to NN_NONE. Ignore a specific lifetime with rewind->ignore.
 * Resolve the returned reference before use in the current world. On error, leave
 * both the hit and the sampled tick unchanged. */
physics_status_t physics_history_cast(const physics_history_t *history, physics_segment_hit_t *out,
                                      physics_rewind_t *rewind, physics_ray_t ray);

/* Same tick and exact body filter as physics_history_cast. Set sphere.ignore_node
 * to NN_NONE. Like physics_overlap_sphere, include triggers and tangent contacts
 * in original slot order. A short buffer receives a prefix and PHYSICS_ERR_FULL.
 * Return the full count and sampled tick on success or truncation only. */
physics_status_t physics_history_overlap_sphere(const physics_history_t *history,
                                                physics_overlaps_t *out,
                                                physics_rewind_t *rewind, physics_sphere_t sphere);

#endif /* NN_PHYSICS_H */
