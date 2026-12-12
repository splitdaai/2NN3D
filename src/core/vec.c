/* vec.c: owns vec3 arithmetic for the right-handed Y-up frame. */

#include <math.h>

#include "nn3d/vec.h"

static const float VEC_LENGTH_MIN = 0.000001f;

vec3_t vec_make(float x, float y, float z)
{
    return (vec3_t){ .x = x, .y = y, .z = z };
}

vec3_t vec_zero(void)
{
    return vec_make(0.0f, 0.0f, 0.0f);
}

vec3_t vec_up(void)
{
    return vec_make(0.0f, 1.0f, 0.0f);
}

vec3_t vec_add(vec3_t a, vec3_t b)
{
    return vec_make(a.x + b.x, a.y + b.y, a.z + b.z);
}

vec3_t vec_sub(vec3_t a, vec3_t b)
{
    return vec_make(a.x - b.x, a.y - b.y, a.z - b.z);
}

vec3_t vec_scale(vec3_t v, float scale)
{
    return vec_make(v.x * scale, v.y * scale, v.z * scale);
}

float vec_dot(vec3_t a, vec3_t b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

vec3_t vec_cross(vec3_t a, vec3_t b)
{
    return vec_make(a.y * b.z - a.z * b.y,
                    a.z * b.x - a.x * b.z,
                    a.x * b.y - a.y * b.x);
}

float vec_length(vec3_t v)
{
    return sqrtf(vec_dot(v, v));
}

vec3_t vec_normalize(vec3_t v)
{
    float length = vec_length(v);

    if (length <= VEC_LENGTH_MIN)
        return vec_zero();
    return vec_scale(v, 1.0f / length);
}

bool vec_near(vec3_t a, vec3_t b, float epsilon)
{
    return fabsf(a.x - b.x) <= epsilon &&
           fabsf(a.y - b.y) <= epsilon &&
           fabsf(a.z - b.z) <= epsilon;
}

vec3_t vec_clamp(vec3_t v, vec3_t min_v, vec3_t max_v)
{
    return vec_make(vec_clampf(v.x, min_v.x, max_v.x),
                    vec_clampf(v.y, min_v.y, max_v.y),
                    vec_clampf(v.z, min_v.z, max_v.z));
}

float vec_clampf(float v, float min_v, float max_v)
{
    if (v < min_v)
        return min_v;
    if (v > max_v)
        return max_v;
    return v;
}
