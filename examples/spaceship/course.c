/* course.c owns the route and the GPU resources shared by successive flight scenes. */

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "course.h"
#include "nn3d/compiled.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/mesh_recipe.h"
#include "nn3d/path.h"

/* Only propagate placement failures where there is no resource to release. */
#define COURSE_TRY(expr)                                \
    do {                                                \
        ship_course_status_t course_result_ = (expr);   \
        if (course_result_ != SHIP_COURSE_OK)           \
            return course_result_;                      \
    } while (0)

static const vec3_t COURSE_NEUTRAL = {1, 1, 1};

typedef struct {
    mesh_t mesh;
    texture_t texture;
    vec3_t position;
    vec3_t scale;
    scene_material_t material;
} course_mesh_t;

/* Configure the same base colour under either hull finish. */
static scene_material_t course_hull_material(bool lacquer);

/* Resolve a required asset name into caller storage. Report a failed join by name. */
static ship_course_status_t course_path(char path[PATH_BYTES], const char *relative);

/* Load gate centers into required route storage. Report the path or parsing failure. */
static ship_course_status_t course_load_route(spaceship_route_t *route);

/* Upload a required hull. Optionally capture occluders. Report mesh or capture errors. */
static ship_course_status_t course_upload_hull(spaceship_course_t *course,
                                              draw_occluder_t *face);

/* Upload a borrowed pair in asset order. Fail if the assembly cannot be completed. */
static ship_course_status_t course_join_hull(spaceship_course_t *course,
                                            const mesh_cpu_t *body, const mesh_cpu_t *wings);

/* Fill empty CPU storage from a required asset. Report the path with any loader failure. */
static ship_course_status_t course_load_mesh(mesh_cpu_t *mesh, const char *relative);

/* Upload the local gate for a borrowed course. Require a rail. Report build or upload errors. */
static ship_course_status_t course_build_gate(spaceship_course_t *course,
                                             const mesh_cpu_t *rail);

/* Add both marker rows to the required scene. Report node or repeat setup failures. */
static ship_course_status_t course_add_markers(scene_t *scene, course_mesh_t marker, vec3_t center);

/* Place one ring in a borrowed scene. Require a course. Report node or rotation errors. */
static ship_course_status_t course_add_gate(scene_t *scene, const spaceship_course_t *course,
                                           gate_t gate);

/* Populate one root node. Require all pointers. Report which setup step failed. */
static ship_course_status_t course_add_mesh(scene_t *scene, size_t *node,
                                           const course_mesh_t *part);

ship_course_status_t spaceship_course_init(spaceship_course_t *course, draw_occluder_t *face)
{
    static const uint8_t rgba[TEXTURE_CHANNELS] = {UINT8_MAX, UINT8_MAX, UINT8_MAX, UINT8_MAX};
    if (!course)
        return SHIP_COURSE_ERR_ARG;
    ship_course_status_t status = course_load_route(&course->route);
    if (status != SHIP_COURSE_OK)
        return status;
    texture_rgba8_t white = {.pixels = rgba, .bytes = sizeof(rgba), .width_px = 1, .height_px = 1};
    if (texture_upload_rgba(&course->white, white, TEXTURE_SRGB) != TEXTURE_OK)
        return SHIP_COURSE_ERR_TEXTURE;
    status = course_upload_hull(course, face);
    if (status != SHIP_COURSE_OK)
        return status;
    mesh_cpu_t rail = {0};
    status = course_load_mesh(&rail, "assets/meshes/rail.obj");
    if (status != SHIP_COURSE_OK)
        return status;
    if (mesh_upload(&course->rail, &rail) != MESH_OK)
        status = SHIP_COURSE_ERR_UPLOAD;
    else
        status = course_build_gate(course, &rail);
    mesh_cpu_deinit(&rail);
    return status;
}

ship_course_status_t spaceship_course_place(spaceship_course_t *course, scene_t *scene)
{
    static const vec3_t unit_scale = {1, 1, 1};
    static const vec3_t band_orange = {1, 0.25f, 0.02f};
    static const float band_glow = 0.35f;
    if (!course || !scene)
        return SHIP_COURSE_ERR_ARG;
    if (windsock_init(&course->wind, &SHIP_CLOTH) != WINDSOCK_OK)
        return SHIP_COURSE_ERR_WIND;
    course_mesh_t hull = {
        .mesh = course->hull, .texture = course->white,
        .scale = unit_scale, .material = course_hull_material(course->lacquer)
    };
    COURSE_TRY(course_add_mesh(scene, &course->ship, &hull));
    depth_pyramid_t *depth = course->depth;
    if (depth && scene_capture_ref(scene, &depth->sources[0].node, course->ship) != SCENE_OK)
        return SHIP_COURSE_ERR_DEPTH_BIND;
    course_mesh_t band = {
        .mesh = course->rail, .texture = course->white,
        .scale = unit_scale, .material = scene_material_default()
    };
    band.material.emissive_strength = 1;
    for (size_t i = 0; i < WINDSOCK_BANDS; ++i) {
        band.material.tint = i == 1 ? unit_scale : band_orange;
        band.material.emissive = vec_scale(band.material.tint, band_glow);
        COURSE_TRY(course_add_mesh(scene, &course->bands[i], &band));
        if (scene_set_parent(scene, course->bands[i], course->ship) != SCENE_OK)
            return SHIP_COURSE_ERR_TRANSFORM;
    }
    for (size_t gate = 0; gate < SPACESHIP_GATE_COUNT; ++gate) {
        COURSE_TRY(course_add_gate(scene, course, course->route.records[gate]));
    }
    return SHIP_COURSE_OK;
}

ship_course_status_t spaceship_course_beacons(const spaceship_course_t *course,
                                             scene_t *scene)
{
    if (!course || !scene)
        return SHIP_COURSE_ERR_ARG;
    course_mesh_t marker = {
        .mesh = course->rail, .texture = course->white,
        .scale = {0.25f, 0.25f, 0.25f}, .material = scene_material_default()
    };
    marker.material.tint = vec_make(0.04f, 0.6f, 1);
    marker.material.emissive = marker.material.tint;
    marker.material.emissive_strength = 1;
    for (size_t gate = 0; gate < SPACESHIP_GATE_COUNT; ++gate) {
        COURSE_TRY(course_add_markers(scene, marker, course->route.records[gate].center));
    }
    return SHIP_COURSE_OK;
}

void spaceship_course_deinit(spaceship_course_t *course)
{
    assert(course);
    mesh_deinit(&course->gate);
    mesh_deinit(&course->rail);
    course->hull = mesh_empty();
    render_parts_deinit(&course->airframe);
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

static ship_course_status_t course_path(char path[PATH_BYTES], const char *relative)
{
    assert(path && relative);
    path_status_t status = path_join(path, PATH_BYTES, host_base_path(), relative);
    if (status == PATH_OK)
        return SHIP_COURSE_OK;
    const char *reason = status == PATH_ERR_LIMIT ? "path too long" : "invalid asset path";
    fprintf(stderr, "%s. %s.\n", relative, reason);
    return SHIP_COURSE_ERR_PATH;
}

static ship_course_status_t course_load_route(spaceship_route_t *route)
{
    assert(route);
    char path[PATH_BYTES] = {0};
    COURSE_TRY(course_path(path, "assets/route.txt"));
    size_t line = 0;
    gate_status_t status = spaceship_route_load(route, &line, path);
    if (status != GATE_OK)
        fprintf(stderr, "%s line %zu. %s.\n", path, line, gate_message(status));
    return status == GATE_OK ? SHIP_COURSE_OK : SHIP_COURSE_ERR_ROUTE;
}

static ship_course_status_t course_upload_hull(spaceship_course_t *course,
                                              draw_occluder_t *face)
{
    assert(course && !mesh_is_live(course->hull));
    mesh_cpu_t body = {0};
    mesh_cpu_t wings = {0};
    ship_course_status_t status = course_load_mesh(&body, "assets/meshes/body.obj");
    if (status == SHIP_COURSE_OK)
        status = course_load_mesh(&wings, "assets/meshes/wings.obj");
    if (status == SHIP_COURSE_OK)
        status = course_join_hull(course, &body, &wings);
    if (status == SHIP_COURSE_OK && face &&
        draw_capture_occluder(face, course->hull, &body, 0) != DRAW_OK)
        status = SHIP_COURSE_ERR_FACE;
    depth_pyramid_t *depth = course->depth;
    if (status == SHIP_COURSE_OK && depth) {
        const mesh_cpu_t parts[] = {body, wings};
        size_t count = sizeof(parts) / sizeof(*parts);
        if (depth_capture_parts(depth->sources, course->hull, parts, count) != DRAW_OK)
            status = SHIP_COURSE_ERR_DEPTH_CAPTURE;
    }
    mesh_cpu_deinit(&wings);
    mesh_cpu_deinit(&body);
    return status;
}

static ship_course_status_t course_join_hull(spaceship_course_t *course,
                                            const mesh_cpu_t *body, const mesh_cpu_t *wings)
{
    assert(course && body && wings);
    render_parts_t *owner = &course->airframe;
    size_t vertices = body->vertex_count + wings->vertex_count;
    size_t indices = body->index_count + wings->index_count;
    if (render_parts_init(owner, vertices, indices) != RENDER_OK ||
        render_parts_append(owner, body, COURSE_NEUTRAL) != RENDER_OK ||
        render_parts_append(owner, wings, COURSE_NEUTRAL) != RENDER_OK)
        return SHIP_COURSE_ERR_HULL;
    if (render_parts_drawable(owner, &course->hull) != RENDER_OK)
        return SHIP_COURSE_ERR_UPLOAD;
    return SHIP_COURSE_OK;
}

static ship_course_status_t course_load_mesh(mesh_cpu_t *mesh, const char *relative)
{
    assert(mesh && relative);
    char path[PATH_BYTES] = {0};
    ship_course_status_t joined = course_path(path, relative);
    if (joined != SHIP_COURSE_OK)
        return joined;
#ifdef NN3D_COMPILED_ASSETS
    static const char *const reasons[] = {
        [COMPILED_ERR_ARG] = "invalid compiled mesh argument",
        [COMPILED_ERR_FILE] = "cannot read compiled mesh",
        [COMPILED_ERR_FORMAT] = "invalid compiled mesh format",
        [COMPILED_ERR_ALLOC] = "cannot allocate compiled mesh"
    };
    compiled_status_t status = compiled_mesh_load(mesh, path);
    if (status == COMPILED_OK)
        return SHIP_COURSE_OK;
    size_t index = (size_t)status;
#else
    static const char *const reasons[] = {
        [-MESH_ERR_ARG] = "invalid OBJ argument",
        [-MESH_ERR_FILE] = "cannot read OBJ file",
        [-MESH_ERR_ALLOC] = "cannot allocate OBJ mesh",
        [-MESH_ERR_LIMIT] = "OBJ exceeds mesh limits",
        [-MESH_ERR_PARSE] = "invalid OBJ geometry"
    };
    mesh_status_t status = mesh_cpu_parse_obj(mesh, path);
    if (status == MESH_OK)
        return SHIP_COURSE_OK;
    size_t index = (size_t)-status;
#endif
    const char *reason = index < sizeof(reasons) / sizeof(*reasons) ? reasons[index] : NULL;
    fprintf(stderr, "%s. %s (status %d).\n", path, reason ? reason : "mesh load failed",
            (int)status);
    return SHIP_COURSE_ERR_MESH;
}

static ship_course_status_t course_build_gate(spaceship_course_t *course,
                                             const mesh_cpu_t *rail)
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
    ship_course_status_t status = course_load_mesh(&ring, "assets/meshes/gate.n3m");
    if (status != SHIP_COURSE_OK)
        return status;
#else
    if (game_build_mesh(&ring, rail, "meshes/gate.n3m") != MESH_OK)
        return SHIP_COURSE_ERR_GATE;
#endif
    bool uploaded = mesh_upload(&course->gate, &ring) == MESH_OK;
    mesh_cpu_deinit(&ring);
    return uploaded ? SHIP_COURSE_OK : SHIP_COURSE_ERR_UPLOAD;
}

static ship_course_status_t course_add_markers(scene_t *scene, course_mesh_t marker, vec3_t center)
{
    /* Along the +Z approach, the 0.25 m scale yields markers 3 m apart with
     * 0.75 m of vertical travel each way. The crest moves toward the gate. */
    static const scene_detail_t row = {
        .repeat = {.step_m = {0, 0, 12}, .excursion_m = {0, 3, 0},
                   .speed_rad_s = 3, .stride_rad = 0.7f, .count = 14}
    };
    static const vec3_t offsets[] = {{-7, -3, 2}, {7, -3, 2}};
    assert(scene);
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        marker.position = vec_add(center, offsets[i]);
        size_t node = NN_NONE;
        COURSE_TRY(course_add_mesh(scene, &node, &marker));
        if (scene_set_detail(scene, node, &row) != SCENE_OK)
            return SHIP_COURSE_ERR_BEACON;
    }
    return SHIP_COURSE_OK;
}

static ship_course_status_t course_add_gate(scene_t *scene, const spaceship_course_t *course,
                                           gate_t gate)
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
    COURSE_TRY(course_add_mesh(scene, &node, &ring));
    if (scene_set_rotation(scene, node, rotation) != SCENE_OK)
        return SHIP_COURSE_ERR_TRANSFORM;
    return SHIP_COURSE_OK;
}

static ship_course_status_t course_add_mesh(scene_t *scene, size_t *node,
                                           const course_mesh_t *part)
{
    assert(scene && node && part);
    if (scene_add(scene, node, NN_NONE) != SCENE_OK)
        return SHIP_COURSE_ERR_NODE;
    if (scene_set_drawable(scene, *node, part->mesh, part->texture) != SCENE_OK)
        return SHIP_COURSE_ERR_DRAWABLE;
    if (scene_set_position(scene, *node, part->position) != SCENE_OK ||
        scene_set_scale(scene, *node, part->scale) != SCENE_OK)
        return SHIP_COURSE_ERR_TRANSFORM;
    if (scene_set_material(scene, *node, part->material) != SCENE_OK)
        return SHIP_COURSE_ERR_MATERIAL;
    return SHIP_COURSE_OK;
}
