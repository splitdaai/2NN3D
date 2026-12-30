#ifndef NN_INSPECTOR_H
#define NN_INSPECTOR_H

#include "nn3d/draw_queue.h"

typedef enum {
    INSPECTOR_OK = 0,
    INSPECTOR_ERR_ARG
} inspector_status_t;

typedef enum {
    INSPECTOR_STAY,
    INSPECTOR_NEXT,
    INSPECTOR_PREVIOUS
} inspector_step_t;

/* Zero-initialize once per view. Only selected persists across samples. A missing
 * selection means the scene has no drawable nodes. Texture names are diagnostic
 * values only. This snapshot never owns or extends the lifetime of any resource. */
typedef struct {
    nn_ref_t selected;
    size_t parent;
    vec3_t position;
    scene_material_t material;
    uint32_t texture;
    int32_t triangles;
    bool visible;
    bool colour;
    bool caster;
} inspector_t;

/* Read the unchanged presentation scene with its matching main draw queue. Cycle
 * through drawable slots including hidden ones. A stale selection starts fresh.
 * NULL arguments, invalid counts or an unknown step return INSPECTOR_ERR_ARG
 * without changing the selection. */
inspector_status_t inspector_sample(inspector_t *inspector, const scene_t *scene,
                                    const draw_queue_t *queue, inspector_step_t step);

#endif /* NN_INSPECTOR_H */
