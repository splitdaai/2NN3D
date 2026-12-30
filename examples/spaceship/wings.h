#ifndef SPACESHIP_WINGS_H
#define SPACESHIP_WINGS_H

#include "course.h"
#include "nn3d/gltf_gpu.h"

typedef struct {
    bool enabled;
    double time_s;
    gltf_asset_t *asset;
    gltf_gpu_t *gpu;
} spaceship_wings_t;

/* Load the animated hull for desktop flight. Deinit even on failure. */
bool spaceship_wings_init(spaceship_wings_t *wings);

/* Draw the interpolated shape in place of the flight hull. False on an invalid clip or upload. */
bool spaceship_wings_present(const spaceship_wings_t *wings, scene_t *display,
                             const spaceship_course_t *course, float speed_mps);

/* Release the optional hull in its current context. Safe before loading. */
void spaceship_wings_deinit(spaceship_wings_t *wings);

#endif
