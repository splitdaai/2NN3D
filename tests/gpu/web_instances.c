/* Exercise the public validation and ownership contract in both real browser contexts. */

#include <math.h>

#include "nn3d/web_instances.h"

bool formation_check(void)
{
    mesh_vertex_t vertices[] = {
        {.px = -1, .nz = 1}, {.px = 1, .nz = 1}, {.py = 1, .nz = 1}
    };
    uint32_t indices[] = {0, 1, 3};
    mesh_cpu_t mesh = {vertices, indices, 3, 3};
    instance_t item = {.tint = {1, 0, 1}, .scale = 1};
    if (web_instances_create(&mesh, &item, 1))
        return false;
    indices[2] = 2;
    if (web_instances_create(&mesh, &item, 0) || web_instances_create(&mesh, &item, SIZE_MAX))
        return false;
    web_instances_t *batch = web_instances_create(&mesh, &item, 1);
    if (!batch)
        return false;
    bool ok = !web_instances_update(batch, SIZE_MAX, &item, 1) &&
              !web_instances_update(batch, 0, &item, 0) &&
              !web_instances_update(batch, 0, &item, 2) &&
              !web_instances_update(batch, 1, &item, 1);
    item.yaw_rad = NAN;
    web_instances_view_t view = {.view_proj = mat_identity()};
    ok = ok && !web_instances_update(batch, 0, &item, 1) && web_instances_draw(batch, &view);
    web_instances_t *list[] = {batch, NULL};
    ok = ok && !web_instances_draw_many(NULL, 1, &view) &&
         !web_instances_draw_many(list, 0, &view) &&
         !web_instances_draw_many(list, SIZE_MAX, &view) &&
         !web_instances_draw_many(list, 1, NULL) &&
         !web_instances_draw_many(list, 2, &view);
    view.view_proj.m[0] = NAN;
    ok = ok && !web_instances_draw(batch, &view);
    web_instances_destroy(batch);
    web_instances_destroy(NULL);
    return ok;
}
