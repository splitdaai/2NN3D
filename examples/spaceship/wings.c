/* Configure the hull clips for a continuous transition from hovering to cruising. */

#include <assert.h>

#include "nn3d/host.h"
#include "nn3d/path.h"
#include "wings.h"

enum { WINGS_HOVER, WINGS_CRUISE };
static const float WINGS_CRUISE_MPS = 36;

bool spaceship_wings_init(spaceship_wings_t *wings)
{
    assert(wings && wings->enabled);
    char path[PATH_BYTES];
    const char *hull = "assets/meshes/folding.gltf";
    return path_join(path, sizeof(path), host_base_path(), hull) == PATH_OK &&
           gltf_asset_create(&wings->asset, path) == GLTF_OK &&
           gltf_gpu_create(&wings->gpu, wings->asset) == GLTF_OK;
}

bool spaceship_wings_present(const spaceship_wings_t *wings, scene_t *display,
                             const spaceship_course_t *course, float speed_mps)
{
    assert(wings && wings->gpu && display && course);
    gltf_morph_cursor_t hover = {.clip = WINGS_HOVER, .time_s = wings->time_s, .loop = true};
    gltf_morph_cursor_t cruise = {.clip = WINGS_CRUISE, .time_s = wings->time_s, .loop = true};
    float blend = vec_clampf(speed_mps / WINGS_CRUISE_MPS, 0, 1);
    gltf_morph_pose_t slow = {0};
    gltf_morph_pose_t fast = {0};
    mesh_t hull = {0};
    return gltf_morph_sample(wings->asset, &slow, hover) == GLTF_OK &&
           gltf_morph_sample(wings->asset, &fast, cruise) == GLTF_OK &&
           gltf_morph_blend(&slow, &slow, &fast, blend) == GLTF_OK &&
           gltf_gpu_morph(wings->gpu, &hull, &slow) == GLTF_OK &&
           scene_set_drawable(display, course->ship, hull, course->white) == SCENE_OK;
}

void spaceship_wings_deinit(spaceship_wings_t *wings)
{
    assert(wings);
    gltf_gpu_destroy(wings->gpu);
    gltf_asset_destroy(wings->asset);
    *wings = (spaceship_wings_t){0};
}
