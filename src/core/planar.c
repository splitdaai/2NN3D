/* planar.c: a mirrored camera and its full-resolution rotation budget. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/planar.h"

enum { PLANAR_AXES = 3, PLANAR_FOCAL_Y = MAT_ORDER + 1 };
static const float PLANAR_TOLERANCE = 0.0001f;
static const float PLANAR_QUALITY_PX = 0.35f;
static const float PLANAR_PERFORMANCE_PX = 0.75f;
static const float PLANAR_HALF = 0.5f;
static const float PLANAR_DOUBLE = 2;

/* Project current corner rays into the saved camera. Both eyes must coincide. */
static bool planar_within_budget(const planar_view_t *saved, const planar_view_t *now);

bool planar_is_valid(const planar_surface_t *surface)
{
    if (!surface || surface->preset < PLANAR_QUALITY || surface->preset > PLANAR_ULTRA ||
        !(surface->strength >= 0 && surface->strength <= 1))
        return false;
    vec3_t n = surface->normal;
    float offset = vec_dot(surface->point, n);
    return fabsf(vec_length(n) - 1) <= PLANAR_TOLERANCE && isfinite(PLANAR_DOUBLE * offset);
}

mat4_t planar_reflection(const planar_surface_t *surface)
{
    assert(planar_is_valid(surface));
    vec3_t n = vec_normalize(surface->normal);
    float axis[PLANAR_AXES] = {n.x, n.y, n.z};
    mat4_t result = mat_identity();
    for (size_t col = 0; col < PLANAR_AXES; col++) {
        for (size_t row = 0; row < PLANAR_AXES; row++)
            result.m[col * MAT_ORDER + row] -= PLANAR_DOUBLE * axis[col] * axis[row];
    }
    vec3_t shift = vec_scale(n, PLANAR_DOUBLE * vec_dot(surface->point, n));
    return mat_replace_translation(result, shift);
}

bool planar_needs_capture(const planar_view_t *captured, const planar_view_t *current)
{
    if (!captured || !current || !planar_is_valid(&current->surface) ||
        current->surface.preset == PLANAR_ULTRA || current->width_px <= 0 ||
        current->height_px <= 0)
        return true;
    const planar_surface_t *a = &captured->surface;
    const planar_surface_t *b = &current->surface;
    if (a->node.slot != b->node.slot || a->node.generation != b->node.generation ||
        a->revision != b->revision || !vec_near(a->point, b->point, 0) ||
        !vec_near(a->normal, b->normal, 0) || captured->content != current->content ||
        captured->indirect_revision != current->indirect_revision ||
        captured->width_px != current->width_px || captured->height_px != current->height_px ||
        captured->floating != current->floating ||
        memcmp(captured->projection.m, current->projection.m, sizeof(current->projection.m)) ||
        !vec_near(mat_translation(captured->camera), mat_translation(current->camera), 0))
        return true;
    return !planar_within_budget(captured, current);
}

static bool planar_within_budget(const planar_view_t *saved, const planar_view_t *now)
{
    float limit = now->surface.preset == PLANAR_PERFORMANCE ? PLANAR_PERFORMANCE_PX :
                                                             PLANAR_QUALITY_PX;
    float fx = now->projection.m[0];
    float fy = now->projection.m[PLANAR_FOCAL_Y];
    mat4_t view = mat_identity();
    if (!(fx > 0 && fy > 0) || mat_rigid_inverse(&view, saved->camera) != MAT_OK)
        return false;
    /* The same reflection occurs on both sides of this relative transform, cancelling
     * exactly. A pixel at fixed eye position therefore needs no depth estimate. */
    mat4_t relative = mat_mul(view, now->camera);
    static const float signs[] = {-1, 1};
    for (size_t i = 0; i < sizeof(signs) / sizeof(signs[0]); i++) {
        for (size_t j = 0; j < sizeof(signs) / sizeof(signs[0]); j++) {
            float x = signs[i], y = signs[j];
            vec3_t ray = mat_mul_dir(relative, vec_make(x / fx, y / fy, -1));
            if (!(ray.z < 0))
                return false;
            float dx = (fx * ray.x / -ray.z - x) * PLANAR_HALF * (float)now->width_px;
            float dy = (fy * ray.y / -ray.z - y) * PLANAR_HALF * (float)now->height_px;
            if (!(dx * dx + dy * dy <= limit * limit))
                return false;
        }
    }
    return true;
}
