/* course.c owns the route and the GPU resources shared by successive flight scenes. */

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "course.h"
#include "nn3d/compiled.h"
#include "nn3d/host.h"
#include "nn3d/mesh_batch.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/mesh_recipe.h"
#include "nn3d/path.h"

typedef struct {
    mesh_t mesh;
    texture_t texture;
    vec3_t position;
    vec3_t scale;
    scene_material_t material;
} course_mesh_t;

/* Configure the same base colour under either hull finish. */
static scene_material_t course_hull_material(bool lacquer);

/* Load the very same gate centers used for flight and drawing. */
static bool course_load_route(spaceship_route_t *route);

/* Load the CPU geometry of a source or compiled mesh. */
static bool course_load_mesh(mesh_cpu_t *mesh, const char *relative);

/* Load the first hull part from its source or compiled asset. */
static bool course_body(mesh_cpu_t *body);

/* Upload the borrowed body and any winglets. Keep partial GPU resources with course. */
static bool course_upload_hull(spaceship_course_t *course, const mesh_cpu_t *body);

#ifndef NN3D_COMPILED_ASSETS
/* Reproduce the complete body and wing triangle order for the optional depth hierarchy. */
static bool course_capture_hull(spaceship_course_t *course, const mesh_cpu_t *body,
                                const mesh_cpu_t *wings);
#endif

/* Upload the local gate from the recipe or its compiled mesh. */
static bool course_build_gate(spaceship_course_t *course, const mesh_cpu_t *rail);

/* Place an illuminated octagon around one checkpoint. */
static bool course_add_gate(scene_t *scene, const spaceship_course_t *course, gate_t gate);

/* Create one visible root node with the supplied local transform and material. */
static bool course_add_mesh(scene_t *scene, size_t *node, const course_mesh_t *part);

bool spaceship_course_init(spaceship_course_t *course, draw_occluder_t *face)
{
    static const uint8_t rgba[TEXTURE_CHANNELS] = {UINT8_MAX, UINT8_MAX, UINT8_MAX, UINT8_MAX};
    assert(course);
    if (!course_load_route(&course->route))
        return false;
    texture_rgba8_t white = {.pixels = rgba, .bytes = sizeof(rgba), .width_px = 1, .height_px = 1};
    if (texture_upload_rgba(&course->white, white, TEXTURE_SRGB) != TEXTURE_OK)
        return false;
    mesh_cpu_t body = {0};
    mesh_cpu_t rail = {0};
    bool uploaded = course_body(&body) && course_upload_hull(course, &body) &&
                    (!face || draw_capture_occluder(face, course->hull, &body, 0) == DRAW_OK) &&
                    course_load_mesh(&rail, "assets/meshes/rail.obj") &&
                    mesh_upload(&course->rail, &rail) == MESH_OK &&
                    course_build_gate(course, &rail);
    mesh_cpu_deinit(&rail);
    mesh_cpu_deinit(&body);
    return uploaded;
}

static bool course_body(mesh_cpu_t *body)
{
    assert(body);
#ifdef NN3D_COMPILED_ASSETS
    return course_load_mesh(body, "assets/meshes/hull.obj");
#else
    return course_load_mesh(body, "assets/meshes/body.obj");
#endif
}

bool spaceship_course_place(spaceship_course_t *course, scene_t *scene)
{
    static const vec3_t unit_scale = {1, 1, 1};
    static const vec3_t band_orange = {1, 0.25f, 0.02f};
    static const float band_glow = 0.35f;
    assert(course && scene);
    if (windsock_init(&course->wind, &SHIP_CLOTH) != WINDSOCK_OK)
        return false;
    course_mesh_t hull = {
        .mesh = course->hull, .texture = course->white,
        .scale = unit_scale, .material = course_hull_material(course->lacquer)
    };
    if (!course_add_mesh(scene, &course->ship, &hull))
        return false;
    depth_pyramid_t *depth = course->depth;
    if (depth && scene_capture_ref(scene, &depth->sources[0].node, course->ship) != SCENE_OK)
        return false;
    course_mesh_t band = {
        .mesh = course->rail, .texture = course->white,
        .scale = unit_scale, .material = scene_material_default()
    };
    band.material.emissive_strength = 1;
    for (size_t i = 0; i < WINDSOCK_BANDS; ++i) {
        band.material.tint = i == 1 ? unit_scale : band_orange;
        band.material.emissive = vec_scale(band.material.tint, band_glow);
        if (!course_add_mesh(scene, &course->bands[i], &band) ||
            scene_set_parent(scene, course->bands[i], course->ship) != SCENE_OK)
            return false;
    }
    for (size_t gate = 0; gate < SPACESHIP_GATE_COUNT; ++gate) {
        if (!course_add_gate(scene, course, course->route.records[gate]))
            return false;
    }
    return true;
}

bool spaceship_course_beacons(const spaceship_course_t *course, scene_t *scene)
{
    /* Along the +Z approach, the 0.25 m scale yields markers 3 m apart with
     * 0.75 m of vertical travel each way. The crest moves toward the gate. */
    static const scene_detail_t row = {
        .repeat = {.step_m = {0, 0, 12}, .excursion_m = {0, 3, 0},
                   .speed_rad_s = 3, .stride_rad = 0.7f, .count = 14}
    };
    static const vec3_t offsets[] = {{-7, -3, 2}, {7, -3, 2}};
    assert(course && scene);
    course_mesh_t marker = {
        .mesh = course->rail, .texture = course->white,
        .scale = {0.25f, 0.25f, 0.25f}, .material = scene_material_default()
    };
    marker.material.tint = vec_make(0.04f, 0.6f, 1);
    marker.material.emissive = marker.material.tint;
    marker.material.emissive_strength = 1;
    for (size_t gate = 0; gate < SPACESHIP_GATE_COUNT; ++gate) {
        vec3_t center = course->route.records[gate].center;
        for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
            marker.position = vec_add(center, offsets[i]);
            size_t node = NN_NONE;
            if (!course_add_mesh(scene, &node, &marker) ||
                scene_set_detail(scene, node, &row) != SCENE_OK)
                return false;
        }
    }
    return true;
}

void spaceship_course_deinit(spaceship_course_t *course)
{
    assert(course);
    mesh_deinit(&course->gate);
    mesh_deinit(&course->rail);
#ifdef NN3D_COMPILED_ASSETS
    mesh_deinit(&course->hull);
#else
    course->hull = mesh_empty();
    render_parts_deinit(&course->airframe);
#endif
    texture_deinit(&course->white);
}

static scene_material_t course_hull_material(bool lacquer)
{
    static const float lacquer_roughness = 0.28f;
    static const float lacquer_transmission = 0.2f;
    scene_material_t material = scene_material_default();
    material.tint = vec_make(0.02f, 0.42f, 0.72f);
    material.emissive = vec_make(0.01f, 0.12f, 0.26f);
    material.emissive_strength = 1;
    if (lacquer) {
        material.clearcoat = 1;
        material.clearcoat_roughness = lacquer_roughness;
        material.transmission = lacquer_transmission;
    }
    return material;
}

static bool course_load_route(spaceship_route_t *route)
{
    assert(route);
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), host_base_path(), "assets/route.txt") != PATH_OK)
        return false;
    size_t line = 0;
    gate_status_t status = spaceship_route_load(route, &line, path);
    if (status != GATE_OK)
        fprintf(stderr, "%s line %zu. %s.\n", path, line, gate_message(status));
    return status == GATE_OK;
}

static bool course_load_mesh(mesh_cpu_t *mesh, const char *relative)
{
    assert(mesh && relative);
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), host_base_path(), relative) != PATH_OK)
        return false;
#ifdef NN3D_COMPILED_ASSETS
    return compiled_mesh_load(mesh, path) == COMPILED_OK;
#else
    return mesh_cpu_parse_obj(mesh, path) == MESH_OK;
#endif
}

static bool course_upload_hull(spaceship_course_t *course, const mesh_cpu_t *body)
{
    assert(course && body);
#ifdef NN3D_COMPILED_ASSETS
    depth_pyramid_t *depth = course->depth;
    return mesh_upload(&course->hull, body) == MESH_OK &&
           (!depth || depth_capture(depth->sources, course->hull, body) == DRAW_OK);
#else
    static const vec3_t neutral = {1, 1, 1};
    mesh_cpu_t wings = {0};
    if (!course_load_mesh(&wings, "assets/meshes/wings.obj"))
        return false;
    render_parts_t *owner = &course->airframe;
    size_t vertices = body->vertex_count + wings.vertex_count;
    size_t indices = body->index_count + wings.index_count;
    bool ready = render_parts_init(owner, vertices, indices) == RENDER_OK &&
                 render_parts_append(owner, body, neutral) == RENDER_OK &&
                 render_parts_append(owner, &wings, neutral) == RENDER_OK &&
                 render_parts_drawable(owner, &course->hull) == RENDER_OK &&
                 (!course->depth || course_capture_hull(course, body, &wings));
    mesh_cpu_deinit(&wings);
    return ready;
#endif
}

#ifndef NN3D_COMPILED_ASSETS
static bool course_capture_hull(spaceship_course_t *course, const mesh_cpu_t *body,
                                const mesh_cpu_t *wings)
{
    assert(course && course->depth && body && wings);
    scene_material_t material = scene_material_default();
    const mesh_part_t parts[] = {
        {.mesh = body, .texture = course->white, .material = &material, .local = mat_identity()},
        {.mesh = wings, .texture = course->white, .material = &material, .local = mat_identity()}
    };
    const size_t count = sizeof(parts) / sizeof(parts[0]);
    mesh_cpu_t combined = {0};
    size_t used = 0;
    if (mesh_batch_next(&combined, &used, parts, count) != MESH_OK)
        return false;
    depth_source_t *source = course->depth->sources;
    bool ready = used == count && depth_capture(source, course->hull, &combined) == DRAW_OK;
    mesh_cpu_deinit(&combined);
    return ready;
}
#endif

static bool course_build_gate(spaceship_course_t *course, const mesh_cpu_t *rail)
{
#ifdef NN3D_RENDER_PLAN
    (void)rail;
#endif
    assert(course && rail);
    scene_material_t material = scene_material_default();
    material.tint = vec_make(0.80f, 0.35f, 0.06f);
    material.emissive = vec_make(0.50f, 0.17f, 0.03f);
    material.emissive_strength = 1;
    course->gate_material = material;
    mesh_cpu_t ring = {0};
#ifdef NN3D_RENDER_PLAN
    if (!course_load_mesh(&ring, "assets/meshes/gate.n3m"))
        return false;
#else
    if (game_build_mesh(&ring, rail, "meshes/gate.n3m") != MESH_OK)
        return false;
#endif
    bool uploaded = mesh_upload(&course->gate, &ring) == MESH_OK;
    mesh_cpu_deinit(&ring);
    return uploaded;
}

static bool course_add_gate(scene_t *scene, const spaceship_course_t *course, gate_t gate)
{
    assert(scene && course);
    vec3_t facing = gate.facing;
    float yaw = atan2f(-facing.x, -facing.z);
    float pitch = asinf(vec_clampf(facing.y, -1, 1));
    quat_t rotation = quat_from_euler(vec_make(pitch, yaw, 0));
    course_mesh_t ring = {
        .mesh = course->gate, .texture = course->white, .position = gate.center,
        .scale = {1, 1, 1}, .material = course->gate_material
    };
    size_t node = NN_NONE;
    return course_add_mesh(scene, &node, &ring) &&
           scene_set_rotation(scene, node, rotation) == SCENE_OK;
}

static bool course_add_mesh(scene_t *scene, size_t *node, const course_mesh_t *part)
{
    assert(scene && node && part);
    return scene_add(scene, node, NN_NONE) == SCENE_OK &&
           scene_set_drawable(scene, *node, part->mesh, part->texture) == SCENE_OK &&
           scene_set_position(scene, *node, part->position) == SCENE_OK &&
           scene_set_scale(scene, *node, part->scale) == SCENE_OK &&
           scene_set_material(scene, *node, part->material) == SCENE_OK;
}
