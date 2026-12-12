#ifndef NN_VEC_H
#define NN_VEC_H

#include <stdbool.h>

typedef struct {
    float x;
    float y;
    float z;
} vec3_t;

/* Builds a vector from components. */
vec3_t vec_make(float x, float y, float z);

/* The zero vector. */
vec3_t vec_zero(void);

/* World up. +Y in the engine frame. */
vec3_t vec_up(void);

/* Component-wise sum. */
vec3_t vec_add(vec3_t a, vec3_t b);

/* Component-wise difference a - b. */
vec3_t vec_sub(vec3_t a, vec3_t b);

/* Scales every component. */
vec3_t vec_scale(vec3_t v, float scale);

/* Dot product. */
float vec_dot(vec3_t a, vec3_t b);

/* Right-handed cross product. */
vec3_t vec_cross(vec3_t a, vec3_t b);

/* Euclidean length. */
float vec_length(vec3_t v);

/* Unit-length v. Returns zero when v is shorter than the module epsilon. */
vec3_t vec_normalize(vec3_t v);

/* True when each component differs by at most epsilon. A NaN difference or epsilon fails. */
bool vec_near(vec3_t a, vec3_t b, float epsilon);

/* Clamps each component into [min_v, max_v]. */
vec3_t vec_clamp(vec3_t v, vec3_t min_v, vec3_t max_v);

/* Clamps a scalar into [min_v, max_v]. */
float vec_clampf(float v, float min_v, float max_v);

#endif /* NN_VEC_H */
