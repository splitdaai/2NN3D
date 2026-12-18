#ifndef NN_RENDER_DAY_H
#define NN_RENDER_DAY_H

#include "nn3d/render.h"

/* The camera pose supplies both the instance distance origin and the daylight rays. */
typedef struct {
    float rays[MAT_NORMAL_FLOATS];
    vec3_t eye;
    float clip_plane[MAT_ORDER]; /* Zero except when rendering the mirrored view. */
} render_day_view_t;

/* Resolve shared surface lighting locations once for a linked mesh or instance program. */
render_lighting_t render_cache_lighting(shader_t shader);

/* Bind the sample for this view to the active surface program. All pointers are borrowed. */
void render_bind_lighting(const render_lighting_t *light, const render_pass_t *pass,
                          const render_day_view_t *day);

#endif /* NN_RENDER_DAY_H */
