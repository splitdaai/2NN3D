#ifndef NN_GLTF_MORPH_H
#define NN_GLTF_MORPH_H

#include "nn3d/gltf.h"

/* Each clip has one weights channel. Key times increase strictly. */
typedef struct {
    float time_s;
    gltf_morph_pose_t pose;
} gltf_morph_key_t;

typedef struct {
    gltf_morph_key_t *keys;
    size_t count;
    bool step;
} gltf_morph_track_t;

typedef struct {
    vec3_t position;
    vec3_t normal;
    vec3_t tangent;
} gltf_delta_t;

/* Deltas are target-major in emitted vertex order. The original vertices survive
 * independently of the default posed mesh used for ordinary static placement. */
typedef struct gltf_morph {
    mesh_vertex_t *base;
    gltf_delta_t *deltas;
    gltf_morph_pose_t rest;
    bool authored_tangent;
    gltf_morph_track_t *tracks;
} gltf_morph_t;

#endif
