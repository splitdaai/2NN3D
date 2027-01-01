#ifndef NN_RENDER_MOTION_H
#define NN_RENDER_MOTION_H

#include "nn3d/render.h"

/* A pose is reusable only in the next frame with the same live node and geometry. */
typedef struct {
    mat4_t model;
    uint64_t generation;
    uint64_t frame;
    uint32_t vao;
    uint16_t vertex_revision;
} render_motion_pose_t;

/* Private lazily allocated state. target.depth borrows the main scene depth attachment. */
typedef struct render_motion {
    render_post_t resolve;
    render_temporal_inputs_t inputs;
    shader_t shader;
    int32_t current;
    int32_t before;
    int32_t viewport;
    render_target_t target;
    mat4_t previous;
    float offset_x;
    float offset_y;
    uintptr_t scene;
    uint64_t frame;
    size_t visible; /* Prior rigid count, or SIZE_MAX for untracked geometry. */
    unsigned still_frames; /* Consecutive verified frames, capped at one sample cycle. */
    float time_s; /* Last simulation time used by procedural rows. */
    bool still; /* Same unjittered camera and complete set of stationary rigid draws. */
    bool active; /* A changed surface needs this frame's velocity texture. */
    render_motion_pose_t poses[SCENE_MAX_NODES];
} render_motion_t;

/* Build the velocity shader once. Retain no partial allocation on failure. */
render_status_t render_motion_init(render_temporal_t *state);

/* Fit integer vectors to the borrowed scene depth texture. Fail on an incomplete target. */
render_status_t render_motion_fit(renderer_t *renderer, const scene_t *scene);

/* Rasterize changed rigid nodes at visible samples of the borrowed scene. */
void render_motion_draw(renderer_t *renderer, const render_pass_t *pass, mat4_t view_proj);

/* Drop image storage on disable while retaining warmed programs. */
void render_motion_release(renderer_t *renderer);

/* Release all motion resources with their original context current. */
void render_motion_deinit(renderer_t *renderer);

#endif /* NN_RENDER_MOTION_H */
