/* Interactive instance viewer. The browser requests one redraw on a camera or visibility edit. */
#include <assert.h>

#include "nn3d/web_instances.h"

enum {
    FORMATION_COLS = 13,
    FORMATION_ROWS = 11,
    FORMATION_COUNT = FORMATION_COLS * FORMATION_ROWS + 1,
    FORMATION_CENTRE = (FORMATION_COUNT - 1) / 2,
    FORMATION_SPLIT = FORMATION_CENTRE + 1,
    FORMATION_REVERSE = 1,
    FORMATION_REPEAT = 2
};

static const float FORMATION_MESH_SCALE = 2.0f;
static const float FORMATION_PITCH_M = 8.0f;
static const float FORMATION_ASPECT = 16.0f / 9.0f;
static const vec3_t FORMATION_PALETTE[] = {
    {0.20f, 0.60f, 0.95f}, {0.29f, 0.91f, 0.76f}, {0.88f, 0.80f, 0.58f}
};

static web_instances_t *batch;
static web_instances_t *second;
static instance_t fleet[FORMATION_COUNT];
static web_instances_view_t view;
static float radius;

/* Borrow a live hull for upload. Leave no live batches on failure. */
static void formation_upload_pair(mesh_cpu_t *hull);

/* Return the record count, or zero on invalid input or upload failure. */
size_t formation_init(bool split)
{
    if (batch)
        return 0;
    mesh_cpu_t hull = {0};
    if (mesh_cpu_parse_obj(&hull, "/hull.obj") != MESH_OK)
        return 0;
    radius = mesh_radius(&hull);
    const size_t colors = sizeof(FORMATION_PALETTE) / sizeof(FORMATION_PALETTE[0]);
    for (size_t i = 0; i < FORMATION_COUNT - 1; ++i) {
        float x = (float)(i % FORMATION_COLS) - (float)(FORMATION_COLS / 2);
        float z = (float)(i / FORMATION_COLS) - (float)(FORMATION_ROWS / 2);
        fleet[i] = (instance_t){
            .position = {.x = x * FORMATION_PITCH_M, .z = z * FORMATION_PITCH_M},
            .yaw_rad = x * 0.035f, .scale = 1, .tint = FORMATION_PALETTE[i % colors]
        };
    }
    /* Coplanar leader tests that compaction preserves input order across workgroups. */
    fleet[FORMATION_COUNT - 1] = fleet[FORMATION_CENTRE];
    fleet[FORMATION_COUNT - 1].tint = vec_make(1, 0.4f, 0.12f);
    if (split)
        formation_upload_pair(&hull);
    else
        batch = web_instances_create(&hull, fleet, FORMATION_COUNT);
    mesh_cpu_deinit(&hull);
    return batch ? FORMATION_COUNT : 0;
}

/* Move the last record on and off camera, leaving the original formation unchanged. */
bool formation_leader(bool visible)
{
    instance_t item = fleet[FORMATION_COUNT - 1];
    item.position.z = visible ? 0 : 120.0f;
    size_t index = FORMATION_COUNT - 1;
    instance_t record = item;
    if (second) {
        index -= FORMATION_SPLIT;
        record.scale /= FORMATION_MESH_SCALE;
    }
    if (!web_instances_update(second ? second : batch, index, &record, 1))
        return false;
    fleet[FORMATION_COUNT - 1] = item;
    return true;
}

/* Render a perspective view looking over the formation. */
bool formation_draw(float pan, uint32_t order)
{
    mat4_t projection, world, inverse;
    mat_perspective_t lens = {
        .fov_y_rad = 0.86f, .aspect = FORMATION_ASPECT, .near_m = 0.5f, .far_m = 65.0f
    };
    vec3_t eye = vec_make(pan, 12, 18);
    vec3_t aim = vec_make(pan, 0, 0);
    if (mat_perspective(&projection, lens) != MAT_OK ||
        mat_camera_world(&world, eye, aim, vec_make(0, 1, 0)) != MAT_OK ||
        mat_rigid_inverse(&inverse, world) != MAT_OK)
        return false;
    view = (web_instances_view_t){
        .view_proj = mat_mul(projection, inverse), .clear = {0.03f, 0.06f, 0.12f},
        .ambient = 0.32f, .light_dir = {0.45f, -1, -0.2f}, .sun_intensity = 0.71f,
        .sun_color = {1, 0.91f, 0.8f}
    };
    if (!second)
        return web_instances_draw(batch, &view);
    web_instances_t *list[] = {batch, second, batch};
    if (order == FORMATION_REVERSE)
        return web_instances_draw_many(list + 1, 2, &view);
    return web_instances_draw_many(list, order == FORMATION_REPEAT ? 3 : 2, &view);
}

/* CPU oracle for the standalone browser check. Never runs during a draw. */
bool formation_visible(size_t i)
{
    return batch && i < FORMATION_COUNT &&
           mat_is_sphere_visible_at(view.view_proj, fleet[i].position, radius * fleet[i].scale);
}

void formation_deinit(void)
{
    web_instances_destroy(second);
    second = NULL;
    web_instances_destroy(batch);
    batch = NULL;
}

static void formation_upload_pair(mesh_cpu_t *hull)
{
    assert(hull && hull->vertices);
    assert(!batch && !second);
    batch = web_instances_create(hull, fleet, FORMATION_SPLIT);
    if (!batch)
        return;
    /* Distinct mesh radii must produce the same world-space geometry and culling. */
    for (size_t i = 0; i < hull->vertex_count; ++i) {
        mesh_vertex_t *point = hull->vertices + i;
        point->px *= FORMATION_MESH_SCALE;
        point->py *= FORMATION_MESH_SCALE;
        point->pz *= FORMATION_MESH_SCALE;
    }
    instance_t records[FORMATION_COUNT - FORMATION_SPLIT];
    for (size_t i = FORMATION_SPLIT; i < FORMATION_COUNT; ++i) {
        records[i - FORMATION_SPLIT] = fleet[i];
        records[i - FORMATION_SPLIT].scale /= FORMATION_MESH_SCALE;
    }
    second = web_instances_create(hull, records, FORMATION_COUNT - FORMATION_SPLIT);
    if (!second) {
        web_instances_destroy(batch);
        batch = NULL;
    }
}
