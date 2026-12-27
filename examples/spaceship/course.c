/* course.c owns the route and the GPU resources shared by successive flight scenes. */

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "course.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/path.h"

typedef struct {
    mesh_t mesh;
    texture_t texture;
    vec3_t position;
    vec3_t scale;
    scene_material_t material;
} course_mesh_t;

/* Load the very same gate centers used for flight and drawing. */
static bool course_load_route(spaceship_route_t *route);

/* Load an OBJ from the asset directory and release the CPU mesh after upload. */
static bool course_upload(mesh_t *mesh, const char *relative);

/* Place an illuminated octagon around one checkpoint. */
static bool course_add_gate(scene_t *scene, const spaceship_course_t *course, gate_t gate);

/* Create one visible root node with the supplied local transform and material. */
static bool course_add_mesh(scene_t *scene, size_t *node, const course_mesh_t *part);

bool spaceship_course_init(spaceship_course_t *course)
{
    static const uint8_t rgba[TEXTURE_CHANNELS] = {UINT8_MAX, UINT8_MAX, UINT8_MAX, UINT8_MAX};
    assert(course);
    if (!course_load_route(&course->route))
        return false;
    texture_rgba8_t white = {.pixels = rgba, .bytes = sizeof(rgba), .width_px = 1, .height_px = 1};
    if (texture_upload_rgba(&course->white, white, TEXTURE_SRGB) != TEXTURE_OK)
        return false;
    return course_upload(&course->hull, "assets/meshes/hull.obj") &&
           course_upload(&course->rail, "assets/meshes/rail.obj");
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
        .scale = unit_scale, .material = scene_material_default()
    };
    hull.material.tint = vec_make(0.02f, 0.42f, 0.72f);
    hull.material.emissive = vec_make(0.01f, 0.12f, 0.26f);
    hull.material.emissive_strength = 1;
    if (!course_add_mesh(scene, &course->ship, &hull))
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

bool spaceship_course_wind(const spaceship_course_t *course, scene_t *scene)
{
    static const vec3_t anchor = {0, 0.1f, 1.25f};
    static const float cube_half = 0.5f;
    assert(course && scene);
    windsock_pose_t pose = windsock_pose(&course->wind, anchor);
    for (size_t i = 0; i < WINDSOCK_BANDS; ++i) {
        size_t node = course->bands[i];
        windsock_transform_t band = pose.bands[i];
        if (scene_set_position_immediate(scene, node, band.position) != SCENE_OK ||
            scene_set_rotation_immediate(scene, node, band.rotation) != SCENE_OK ||
            scene_set_scale(scene, node, vec_scale(band.scale, cube_half)) != SCENE_OK)
            return false;
    }
    return true;
}

void spaceship_course_deinit(spaceship_course_t *course)
{
    assert(course);
    mesh_deinit(&course->rail);
    mesh_deinit(&course->hull);
    texture_deinit(&course->white);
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

static bool course_upload(mesh_t *mesh, const char *relative)
{
    assert(mesh && relative);
    char path[PATH_BYTES];
    if (path_join(path, sizeof(path), host_base_path(), relative) != PATH_OK)
        return false;
    mesh_cpu_t cpu = {0};
    if (mesh_cpu_parse_obj(&cpu, path) != MESH_OK)
        return false;
    mesh_status_t status = mesh_upload(mesh, &cpu);
    mesh_cpu_deinit(&cpu);
    return status == MESH_OK;
}

static bool course_add_gate(scene_t *scene, const spaceship_course_t *course, gate_t gate)
{
    enum { COURSE_GATE_SIDES = 8 };
    static const float rail_width_m = 0.24f;
    static const float side_rad = 0.78539816f;
    static const float tangent_rad = 1.57079633f;
    assert(scene && course);
    scene_material_t material = scene_material_default();
    material.tint = vec_make(0.80f, 0.35f, 0.06f);
    material.emissive = vec_make(0.50f, 0.17f, 0.03f);
    material.emissive_strength = 1;
    vec3_t facing = gate.facing;
    float yaw = atan2f(-facing.x, -facing.z);
    float pitch = asinf(vec_clampf(facing.y, -1, 1));
    quat_t rotation = quat_from_euler(vec_make(pitch, yaw, 0));
    mat4_t basis = quat_matrix(rotation);
    float apothem_m = SPACESHIP_GATE_RADIUS_M * cosf(side_rad / 2);
    float half_side_m = SPACESHIP_GATE_RADIUS_M * sinf(side_rad / 2);
    course_mesh_t rail = {
        .mesh = course->rail, .texture = course->white,
        .scale = vec_make(half_side_m, rail_width_m, rail_width_m), .material = material
    };
    for (size_t side = 0; side < COURSE_GATE_SIDES; ++side) {
        size_t node = NN_NONE;
        float angle = (float)side * side_rad;
        vec3_t offset = vec_make(apothem_m * cosf(angle), apothem_m * sinf(angle), 0);
        rail.position = vec_add(gate.center, mat_mul_dir(basis, offset));
        quat_t tangent = quat_from_euler(vec_make(0, 0, angle + tangent_rad));
        if (!course_add_mesh(scene, &node, &rail) ||
            scene_set_rotation(scene, node, quat_mul(rotation, tangent)) != SCENE_OK)
            return false;
    }
    return true;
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
