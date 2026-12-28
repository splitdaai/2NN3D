#ifndef NN_WINDSOCK_H
#define NN_WINDSOCK_H

#include <stddef.h>

#include "nn3d/ease.h"
#include "nn3d/mat.h"
#include "nn3d/quat.h"

enum { WINDSOCK_MAX_BANDS = 8 };

typedef enum {
    WINDSOCK_OK = 0,
    WINDSOCK_ERR_ARG = -1
} windsock_status_t;

/* Shape and response, owned by the game. Lengths, widths, times, speeds and spring
 * frequencies are finite and positive unless noted. Damping ratios may be zero. */
typedef struct {
    size_t bands;                       /* 1 through WINDSOCK_MAX_BANDS. */
    float width_m[WINDSOCK_MAX_BANDS];  /* One per band, mouth first. */
    float length_m;                     /* Length of one band in still air. */
    float stretch_m;                    /* Extra length per band at full pressure, may be zero. */
    float flat;                         /* Thickness over width when empty, in (0, 1]. */
    float full_mps;                     /* Horizontal airflow that fills the cloth. */
    float turn_min_mps;                 /* Hold the heading below this airflow, may be zero. */
    float hang_rad;                     /* Droop below horizontal at rest, may be zero. */
    float lift_rad;                     /* Rise at full pressure, at most hang_rad. */
    float climb_rad_per_mps;            /* Extra rise per unit of upward airflow, may be zero. */
    float filter_s;                     /* Half-lives for airflow, heading and inflation. */
    float turn_s;                       /* Zero follows immediately. */
    float fill_s;
    ease_spring_tuning_t trail;         /* The loose end, band pitch and stretch. */
    ease_spring_tuning_t lift;
    ease_spring_tuning_t stretch;
    vec3_t gust_mps;                    /* Peak local airflow of a gust, may be zero. */
    float gust_s;                       /* Whole gust, rising then falling. */
} windsock_cfg_t;

/* Each band pivots from the end of the preceding band. */
typedef struct {
    float yaw_rad;
    ease_spring_t lift_rad;
} windsock_band_t;

/* Caller-owned simulation state in the mount's local frame. Read-only after init. */
typedef struct {
    windsock_cfg_t cfg;
    vec3_t wind_mps;
    ease_spring_vec_t tail_mps;
    float fullness; /* 0 empty through 1 full. */
    ease_spring_t extension;
    windsock_band_t bands[WINDSOCK_MAX_BANDS];
    size_t gust; /* Zero before the first gust, then 1 through EASE_COUNT. */
    float remaining_s;
} windsock_t;

typedef struct {
    vec3_t position;
    quat_t rotation;
    vec3_t scale; /* Width, thickness and length for a unit cube. */
} windsock_transform_t;

/* Only the first cfg.bands transforms are set. */
typedef struct {
    windsock_transform_t bands[WINDSOCK_MAX_BANDS];
} windsock_pose_t;

/* Copy the configuration and start hanging in still air. NULL or invalid settings return
 * ERR_ARG without changing the windsock. No allocation or teardown. */
windsock_status_t windsock_init(windsock_t *windsock, const windsock_cfg_t *cfg);

/* Hang at rest and forget any gust. Keeps the configuration. NULL is harmless. */
void windsock_reset(windsock_t *windsock);

/* Start a gust with the next easing curve, wrapping after the last one. NULL is harmless. */
void windsock_gust(windsock_t *windsock);

/* The active gust's static curve label, or NULL without a windsock or gust. */
const char *windsock_label(const windsock_t *windsock);

/* Turn world velocity and wind into airflow along the mount's axes. Pass a world matrix
 * without scale. A mount moving forward along local -Z feels airflow toward +Z. */
vec3_t windsock_airflow(mat4_t mount, vec3_t velocity_mps, vec3_t wind_mps);

/* Advance the cloth in local airflow. Zero or negative time holds the pose. NULL, an
 * uninitialized windsock or a nonfinite input returns ERR_ARG without a change. */
windsock_status_t windsock_step(windsock_t *windsock, vec3_t airflow_mps, float dt_s);

/* Build contiguous band transforms from the attachment point in the mount's local frame.
 * NULL or an uninitialized windsock gives a zero pose. */
windsock_pose_t windsock_pose(const windsock_t *windsock, vec3_t tip);

#endif /* NN_WINDSOCK_H */
