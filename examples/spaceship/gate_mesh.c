/* A single gate recipe for the source game and the offline mesh compiler. */
#include <math.h>
#include <string.h>

#include "nn3d/mesh_batch.h"
#include "nn3d/mesh_recipe.h"
#include "route.h"

enum { COURSE_GATE_SIDES = 8 };

mesh_status_t game_build_mesh(mesh_cpu_t *out, const mesh_cpu_t *rail, const char *name)
{
    static const float rail_width_m = 0.24f;
    static const float side_rad = 0.78539816f;
    static const float tangent_rad = 1.57079633f;
    if (!out || !rail || !name || strcmp(name, "meshes/gate.n3m"))
        return MESH_ERR_ARG;
    /* The batcher only compares texture IDs. All rails share one opaque material. */
    scene_material_t material = scene_material_default();
    float apothem_m = SPACESHIP_GATE_RADIUS_M * cosf(side_rad / 2);
    float half_side_m = SPACESHIP_GATE_RADIUS_M * sinf(side_rad / 2);
    vec3_t scale = vec_make(half_side_m, rail_width_m, rail_width_m);
    mesh_part_t parts[COURSE_GATE_SIDES];
    for (size_t side = 0; side < COURSE_GATE_SIDES; ++side) {
        float angle = (float)side * side_rad;
        vec3_t offset = vec_make(apothem_m * cosf(angle), apothem_m * sinf(angle), 0);
        quat_t tangent = quat_from_euler(vec_make(0, 0, angle + tangent_rad));
        parts[side] = (mesh_part_t){
            .mesh = rail, .texture = {.id = 1}, .material = &material,
            .local = quat_matrix_trs(offset, tangent, scale)
        };
    }
    size_t used = 0;
    return mesh_batch_next(out, &used, parts, COURSE_GATE_SIDES);
}
