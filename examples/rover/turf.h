#ifndef ROVER_TURF_H
#define ROVER_TURF_H

#include "demo.h"

typedef struct turf turf_t;

typedef enum {
    TURF_OK = 0,
    TURF_ERR_ARG,
    TURF_ERR_ALLOC,
    TURF_ERR_SCATTER,
    TURF_ERR_UPLOAD
} turf_status_t;

/* Build from a loaded game, borrowing its stone mesh and texture until turf_destroy.
 * Both pointers are required. On failure *out stays NULL. */
turf_status_t turf_create(turf_t **out, const demo_t *demo);

/* Apply this view's wind and fog. Both pointers are required. Batches are borrowed until
 * the next call to turf_apply or turf_destroy. */
void turf_apply(turf_t *turf, render_pass_t *pass, float elapsed_s, float fog_per_m);

/* Append a tall reed to this presentation only. Service both views' requests
 * before borrowing any mesh for the new frame. A full scene skips the decoration.
 * Returns false if creation or setup of the presentation root fails. */
bool turf_present(turf_t *turf, scene_t *scene, const renderer_t *previous);

/* Release the preview in its original context. Safe on NULL. */
void turf_destroy(turf_t *turf);

#endif /* ROVER_TURF_H */
