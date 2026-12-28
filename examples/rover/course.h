#ifndef ROVER_COURSE_H
#define ROVER_COURSE_H

#include "nn3d/input.h"
#include "nn3d/quat.h"

enum {
    COURSE_MAX_PROPS = 24,
    COURSE_MAX_BINDINGS = 48
};

typedef enum {
    COURSE_OK = 0,
    COURSE_ERR_ARG,
    COURSE_ERR_IO,
    COURSE_ERR_RECORD,
    COURSE_ERR_FIELDS,
    COURSE_ERR_LIMIT,
    COURSE_ERR_INCOMPLETE
} course_status_t;

typedef enum {
    COURSE_SKIN_ROCK = 0,
    COURSE_SKIN_CRATE = 1
} course_skin_t;

/* One crate-mesh prop: where it rests, how large, and whether it moves. */
typedef struct {
    course_skin_t skin;
    float x_m;
    float z_m;
    vec3_t size_m; /* Full dimensions shared by the rendering and physics shapes. */
    quat_t rotation;
    bool dynamic;
} course_prop_t;

/* A non-colliding receiver resting on the terrain. */
typedef struct {
    float x_m;
    float z_m;
    vec3_t size_m;
    vec3_t tint;
    float mix;
} course_panel_t;

/* Course storage outlives the input map that borrows its bindings. */
typedef struct {
    course_prop_t props[COURSE_MAX_PROPS];
    input_axis_bind_t axes[COURSE_MAX_BINDINGS];
    input_edge_bind_t edges[COURSE_MAX_BINDINGS];
    size_t push_prop; /* COURSE_MAX_PROPS when no push-crate was designated. */
    size_t prop_count;
    size_t axis_count;
    size_t edge_count;
    bool has_panel;
    course_panel_t panel;
    bool has_player;
    quat_t player_rotation;
    float player_x;
    float player_z;
} course_t;

/* Reads path into out. On failure out is unusable. line receives the one-based
 * offending line, the next line for missing records at EOF, or zero for open failure. */
course_status_t course_load(course_t *out, size_t *line, const char *path);

/* Human-readable diagnostic for a course status. */
const char *course_message(course_status_t status);

#endif /* ROVER_COURSE_H */
