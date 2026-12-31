/* turf.c: optional ground cover for the Rover course. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "nn3d/color.h"
#include "nn3d/grass.h"
#include "nn3d/mesh_gpu.h"
#include "turf.h"

enum {
    TURF_STONE = 0,
    TURF_GRASS,
    TURF_KINDS,
    TURF_CELL_COLUMNS = 10,
    TURF_CELLS = TURF_CELL_COLUMNS * TURF_CELL_COLUMNS,
    TURF_GRASS_SIDE = 16,
    TURF_STONE_SIDE = 4,
    TURF_REED_FACES = 12,
    TURF_REED_BUDGET = 3072,
    TURF_ITEMS = TURF_CELLS * (TURF_GRASS_SIDE * TURF_GRASS_SIDE +
                               TURF_STONE_SIDE * TURF_STONE_SIDE)
};

static const float TURF_SPAWN_M = 2;
static const float TURF_HALF = 0.5f;
static const float TURF_DISTANCE_M = 24;
static const float TURF_WIND_M = 0.3f;
static const float TURF_REED_RADIUS_M = 1.12f;
static const float TURF_REED_ERROR_M = 0.26f;
static const float TURF_REED_ERROR_PX = 18;
static const vec3_t TURF_REED_OFFSET = {.x = 2, .z = -3};
static const vec3_t TURF_REED_TINT = {.x = 0.68f, .y = 0.85f, .z = 0.22f};
static const scatter_kind_t TURF_KIND[TURF_KINDS] = {
    [TURF_STONE] = {
        .seed = 173, .cell_side = TURF_STONE_SIDE, .density_m2 = 0.25f, .min_gap_m = 0.5f,
        .min_height_m = 0, .max_height_m = 6, .min_up = 0.7f, .max_up = 1,
        .min_scale = 0.15f, .max_scale = 0.35f, .tint = {.x = 1, .y = 1, .z = 1}
    },
    [TURF_GRASS] = {
        .seed = 2026, .cell_side = TURF_GRASS_SIDE, .density_m2 = 6.25f, .min_gap_m = 0.2f,
        .min_height_m = 0, .max_height_m = 6, .min_up = 0.9f, .max_up = 1,
        .min_scale = 0.15f, .max_scale = 0.4f, .tint = {.x = 0.55f, .y = 0.84f, .z = 0.35f}
    }
};

/* The cell table stays live. Keep CPU samples only if a batch still streams. */
struct turf {
    grass_t tuft;
    nn_ref_t reed;
    vec3_t position;
    scene_detail_t detail;
    mesh_cache_t cache;
    mesh_slot_t fine;
    bool upload_failed;
    render_batch_t batches[TURF_KINDS];
    render_resident_t residents[TURF_KINDS];
    instance_t *items;
    instance_cell_t cells[TURF_CELLS * TURF_KINDS];
};

/* Scatter both kinds into owned storage. Fail before upload if the course is invalid. */
static turf_status_t turf_fill(turf_t *turf, const demo_t *demo);

/* Borrow the two materials' handles until the preview is destroyed. */
static void turf_bind_materials(turf_t *turf, const demo_t *demo);

/* Upload static samples after reed placement, keeping streaming as the fallback. */
static void turf_cache_instances(turf_t *turf);

/* Assign one batch its span in the supplied storage. On success advance to unused space. */
static turf_status_t turf_scatter(render_batch_t *batch, scatter_buffer_t *buf,
                                  const terrain_t *terrain, scatter_kind_t kind);

/* Reserve space around the player and authored props in the supplied exclusion table. */
static void turf_exclusions(scatter_exclusion_t *avoid, const course_t *course);

/* Cap the sample density on large courses to stay inside the per-kind cell budget. */
static float turf_density(const terrain_t *terrain, scatter_kind_t kind);

/* Place the taller reed on an accepted grass sample near the starting point. */
static bool turf_reed_init(turf_t *turf, const demo_t *demo);

/* Return the nearest accepted sample in the horizontal plane of a nonempty batch. */
static vec3_t turf_nearest(const render_batch_t *grass, vec3_t target);

/* Upload the additional leaf cards only on demand. Keep the built-in tuft on failure. */
static bool turf_reed_load(turf_t *turf);

turf_status_t turf_create(turf_t **out, const demo_t *demo)
{
    if (out == NULL)
        return TURF_ERR_ARG;
    *out = NULL;
    if (demo == NULL || demo->course.prop_count > COURSE_MAX_PROPS ||
        demo->terrain.grid < TERRAIN_MIN_GRID || !(demo->terrain.cell_m > 0) ||
        !mesh_is_live(demo->crate_mesh) || !texture_is_live(demo->rock_tex))
        return TURF_ERR_ARG;
    turf_t *turf = calloc(1, sizeof(*turf));
    if (turf == NULL)
        return TURF_ERR_ALLOC;
    turf_status_t filled = turf_fill(turf, demo);
    if (filled != TURF_OK) {
        turf_destroy(turf);
        return filled;
    }
    render_status_t uploaded = grass_init(&turf->tuft);
    if (uploaded != RENDER_OK) {
        turf_destroy(turf);
        return TURF_ERR_UPLOAD;
    }
    turf_bind_materials(turf, demo);
    if (!turf_reed_init(turf, demo)) {
        turf_destroy(turf);
        return TURF_ERR_ARG;
    }
    turf_cache_instances(turf);
    *out = turf;
    return TURF_OK;
}

void turf_apply(turf_t *turf, render_pass_t *pass, float elapsed_s, float fog_per_m)
{
    assert(turf && pass);
    for (size_t i = 0; i < TURF_KINDS; i++)
        turf->batches[i].material.fog_per_m = fog_per_m;
    pass->env.wind_dir = vec_make(1, 0, 1);
    pass->env.wind_strength_m = TURF_WIND_M;
    pass->env.wind_time_s = elapsed_s;
    pass->batches = turf->batches;
    pass->batch_count = TURF_KINDS;
}

bool turf_present(turf_t *turf, scene_t *scene, const renderer_t *previous)
{
    assert(turf && scene && previous);
    const render_batch_t *grass = &turf->batches[TURF_GRASS];
    if (!grass->count)
        return true;
    scene_status_t added = scene_present_root(scene, &turf->reed, turf->position);
    if (added != SCENE_OK)
        return added == SCENE_ERR_FULL;

    bool wanted = render_requested_level(previous, turf->reed) == 0;
    if (wanted && !mesh_is_live(turf->fine.mesh) && !turf->upload_failed)
        turf->upload_failed = !turf_reed_load(turf);
    if (!wanted && mesh_is_live(turf->fine.mesh)) {
        mesh_t old = mesh_cache_evict(&turf->cache, 0);
        mesh_deinit(&old);
    }
    scene_material_t leaves = grass->material;
    leaves.tint = TURF_REED_TINT;
    size_t root = turf->reed.slot;
    return scene_set_drawable(scene, root, grass->mesh, grass->texture) == SCENE_OK &&
           scene_set_material(scene, root, leaves) == SCENE_OK &&
           scene_set_detail(scene, root, &turf->detail) == SCENE_OK;
}

void turf_destroy(turf_t *turf)
{
    if (turf == NULL)
        return;
    mesh_t fine = mesh_cache_evict(&turf->cache, 0);
    mesh_deinit(&fine);
    for (size_t i = 0; i < TURF_KINDS; ++i)
        render_resident_deinit(&turf->residents[i]);
    free(turf->items);
    grass_deinit(&turf->tuft);
    free(turf);
}

static vec3_t turf_nearest(const render_batch_t *grass, vec3_t target)
{
    assert(grass && grass->count && grass->instances);
    vec3_t position = grass->instances[0].position;
    float best = INFINITY;
    for (size_t i = 0; i < grass->count; ++i) {
        vec3_t point = grass->instances[i].position;
        vec3_t gap = vec_sub(point, target);
        float distance = gap.x * gap.x + gap.z * gap.z;
        if (distance < best) {
            position = point;
            best = distance;
        }
    }
    return position;
}

static bool turf_reed_init(turf_t *turf, const demo_t *demo)
{
    assert(turf && demo);
    const render_batch_t *grass = &turf->batches[TURF_GRASS];
    if (!grass->count)
        return true;
    vec3_t target = vec_add(vec_make(demo->course.player_x, 0, demo->course.player_z),
                            TURF_REED_OFFSET);
    turf->position = turf_nearest(grass, target);
    turf->detail = (scene_detail_t){
        .cache = &turf->cache, .count = 1, .levels = {{.slot = 0, .error_m = TURF_REED_ERROR_M}},
        .max_error_px = TURF_REED_ERROR_PX, .radius_m = TURF_REED_RADIUS_M,
        .wind_response = 1, .max_distance_m = TURF_DISTANCE_M
    };
    return mesh_cache_init(&turf->cache, &turf->fine, 1, TURF_REED_BUDGET) == MESH_OK;
}

static bool turf_reed_load(turf_t *turf)
{
    assert(turf && !mesh_is_live(turf->fine.mesh));
    mesh_t mesh = {0};
    size_t bytes = 0;
    if (grass_upload_cards(&mesh, &bytes, TURF_REED_FACES) != RENDER_OK)
        return false;
    if (mesh_cache_admit(&turf->cache, 0, mesh, bytes) == MESH_OK)
        return true;
    mesh_deinit(&mesh);
    return false;
}

static turf_status_t turf_fill(turf_t *turf, const demo_t *demo)
{
    assert(turf && demo);
    turf->items = calloc(TURF_ITEMS, sizeof(*turf->items));
    if (!turf->items)
        return TURF_ERR_ALLOC;
    scatter_exclusion_t avoid[COURSE_MAX_PROPS + 1] = {0};
    turf_exclusions(avoid, &demo->course);
    scatter_buffer_t buf = {
        .instances = turf->items, .capacity = TURF_ITEMS,
        .cells = turf->cells, .cell_capacity = TURF_CELLS
    };
    for (size_t i = 0; i < TURF_KINDS; ++i) {
        scatter_kind_t kind = TURF_KIND[i];
        kind.tint = color_linear_rgb(kind.tint);
        kind.density_m2 = turf_density(&demo->terrain, kind);
        kind.exclusions = avoid;
        kind.exclusion_count = demo->course.prop_count + 1;
        turf_status_t status = turf_scatter(&turf->batches[i], &buf, &demo->terrain, kind);
        if (status != TURF_OK)
            return status;
    }
    return TURF_OK;
}

static void turf_bind_materials(turf_t *turf, const demo_t *demo)
{
    assert(turf && demo);
    render_batch_t *stone = &turf->batches[TURF_STONE];
    stone->mesh = demo->crate_mesh;
    stone->texture = demo->rock_tex;
    stone->material.blend = SCENE_OPAQUE;
    render_batch_t *grass = &turf->batches[TURF_GRASS];
    grass->mesh = turf->tuft.mesh;
    grass->texture = turf->tuft.texture;
    grass->grass = true;
#ifdef NN3D_ROVER_ROTATE_UPLOADS
    grass->rotate_uploads = true;
#endif
    grass->material.blend = SCENE_CUTOUT;
    grass->material.cutoff = GRASS_CUTOFF;
}

static void turf_cache_instances(turf_t *turf)
{
    assert(turf && turf->items);
    if (turf->batches[TURF_GRASS].rotate_uploads)
        return;
    for (size_t i = 0; i < TURF_KINDS; ++i) {
        render_batch_t *batch = &turf->batches[i];
        if (batch->count) {
            render_status_t status = render_resident_init(&turf->residents[i], batch);
            if (status != RENDER_OK)
                return;
            batch->resident = &turf->residents[i];
        }
        batch->instances = NULL;
    }
    free(turf->items);
    turf->items = NULL;
}

static turf_status_t turf_scatter(render_batch_t *batch, scatter_buffer_t *buf,
                                  const terrain_t *terrain, scatter_kind_t kind)
{
    assert(batch && buf && terrain);
    scatter_status_t status = scatter_generate(buf, terrain, kind);
    if (status != SCATTER_OK)
        return TURF_ERR_SCATTER;
    *batch = (render_batch_t){
        .instances = buf->instances, .count = buf->count,
        .cells = buf->cells, .cell_count = buf->cell_count,
        .material = {.tint = {.x = 1, .y = 1, .z = 1}}, .max_distance_m = TURF_DISTANCE_M
    };
    buf->instances += buf->count;
    buf->capacity -= buf->count;
    buf->cells += buf->cell_count;
    return TURF_OK;
}

static void turf_exclusions(scatter_exclusion_t *avoid, const course_t *course)
{
    assert(avoid && course && course->prop_count <= COURSE_MAX_PROPS);
    avoid[0] = (scatter_exclusion_t){
        .point = {.x = course->player_x, .z = course->player_z}, .radius_m = TURF_SPAWN_M
    };
    for (size_t i = 0; i < course->prop_count; ++i) {
        const course_prop_t *p = &course->props[i];
        float radius = TURF_HALF * hypotf(p->size_m.x, p->size_m.z);
        avoid[i + 1] = (scatter_exclusion_t){
            .point = {.x = p->x_m, .z = p->z_m}, .radius_m = radius
        };
    }
}

static float turf_density(const terrain_t *terrain, scatter_kind_t kind)
{
    assert(terrain && terrain->grid > 1 && terrain->cell_m > 0);
    float width_m = (float)(terrain->grid - 1) * terrain->cell_m;
    float per_m = (float)(kind.cell_side * TURF_CELL_COLUMNS) / width_m;
    return fminf(kind.density_m2, per_m * per_m);
}
