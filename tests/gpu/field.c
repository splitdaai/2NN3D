/* field.c: a real 20,736-instance render in the same fixture on GL 3.3 and WebGL 2. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/grass.h"
#include "nn3d/host.h"
#include "nn3d/mesh_gpu.h"

enum {
    FIELD_SIDE = 144,
    FIELD_CELL = 24,
    FIELD_COUNT = FIELD_SIDE * FIELD_SIDE,
    FIELD_CELLS = FIELD_COUNT / (FIELD_CELL * FIELD_CELL),
    FIELD_FRAMES = 32,
    FIELD_REUSE_LIMIT = 32,
    FIELD_TAIL_START = FIELD_CELLS / 2,
    FIELD_LAST_BATCH = 2,
    FIELD_GRID = 9,
    FIELD_TUFT_TRIANGLES = 6,
    FIELD_BLOCK_TRIANGLES = 12,
    FIELD_SURFACE_TRIANGLES = 2 * (FIELD_GRID - 1) * (FIELD_GRID - 1),
    FIELD_EXPECTED_TRIANGLES =
        FIELD_COUNT * FIELD_TUFT_TRIANGLES + FIELD_SURFACE_TRIANGLES + FIELD_BLOCK_TRIANGLES +
        GPU_OUTPUT_TRIANGLES,
    FIELD_DRAW_LIMIT = 64
};

static const float FIELD_MAX_DISTANCE_M = 20;
static const float FIELD_STEP_S = 1.0f / 60;
static const double FIELD_NS_PER_MS = 1000000.0;

/* A single test owns the large scene and sample buffers outside the WebAssembly stack. */
typedef struct gpu_field {
    scene_t scene;
    grass_t grass;
    mesh_t mesh;
    instance_t items[FIELD_COUNT];
    instance_cell_t cells[FIELD_CELLS];
    render_batch_t batch;
    size_t ground;
    render_pass_t pass;
    size_t frames;
} gpu_field_t;

/* Create the field once and run its single-frame checks before testing slot reuse. */
static gpu_status_t gpu_field_start(game_t *game);

/* Build both meshes and populate the field from a single patch of terrain. */
static bool gpu_field_init(gpu_field_t *field, terrain_t *terrain, mesh_cpu_t *cpu);

/* Finer tufts must keep the same bounds and report only the bytes uploaded. */
static bool gpu_field_cards(void);

/* Populate borrowed scratch storage using the same terrain as the ground mesh. */
static bool gpu_field_scatter(gpu_field_t *field, const terrain_t *terrain);

/* Two disjoint visible ranges must not submit the instances between them. */
static bool gpu_field_spans(game_t *game, render_pass_t pass);

/* Fill all slots, then submit different spans on later frames until a slot is reused. */
static gpu_status_t gpu_field_rotation(game_t *game, gpu_field_t *field);

/* Report rotations only after checking both upload paths against the same reference. */
static bool gpu_field_uploads(game_t *game, render_pass_t pass, render_batch_t split,
                              uint64_t *out_rotations);

/* Simulate unsupported sync before the first allocation. Restore the pool on return. */
static bool gpu_field_disabled(game_t *game, const render_pass_t *pass);

/* A zero cutoff keeps every texel, including fully transparent ones, like opaque. */
static bool gpu_field_solid(game_t *game, render_pass_t pass);

/* Compare a mixed resident/streamed view with its fully streamed reference. */
static bool gpu_field_resident(game_t *game, gpu_field_t *field, render_pass_t pass);

/* Exercise two disjoint spans, an intervening streamed draw and a return to the same owner. */
static bool gpu_field_mixed(game_t *game, gpu_field_t *field, render_pass_t pass,
                            render_resident_t *resident);

/* Replace only the middle span. Its neighbours must retain their original colours. */
static bool gpu_field_update(game_t *game, render_pass_t pass, render_batch_t *middle,
                             render_resident_t *resident);

/* Refuse invalid edits without disturbing GPU data or state. */
static bool gpu_field_bounds(render_resident_t *resident, const instance_t *items);

/* Refuse ambiguous or out-of-bounds sources before submitting any draws. */
static bool gpu_field_mismatch(game_t *game, render_pass_t pass, render_resident_t *resident);

/* A fully rejected batch must have the same state cost and image as no batch. */
static bool gpu_field_empty(game_t *game, render_pass_t pass);

/* Reuses the fixture camera and block with a level patch of turf in a private scene. */
static gpu_status_t gpu_field_run(game_t *game, gpu_field_t *field);

/* Require invalid ranges and wind configurations to fail before submission. */
static gpu_status_t gpu_field_invalid(game_t *game, render_pass_t pass);

/* Compare wind phases, frame costs and culling in the prepared test view. */
static gpu_status_t gpu_field_checks(game_t *game, render_pass_t pass);

/* Draws once and synchronizes by reading the actual framebuffer. */
static bool gpu_field_frame(game_t *game, const render_pass_t *pass, gpu_frame_t *out);

/* Compares wind phases and counts submitted instances, visible cells and calls. */
static bool gpu_field_wind(game_t *game, render_pass_t pass);

/* Checks receivers against a clear background, with only the block casting. */
static bool gpu_field_shadow(game_t *game, render_pass_t pass);

/* Measures mean render time including a single final readback, excluding swap. */
static bool gpu_field_time(game_t *game, render_pass_t pass);

gpu_status_t gpu_check_field(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    if (game->field_done)
        return GPU_OK;
    if (!game->field) {
        gpu_status_t status = gpu_field_start(game);
        if (status != GPU_OK)
            return status;
    }
    gpu_field_t *field = game->field;
    gpu_status_t status = gpu_field_rotation(game, field);
    if (status != GPU_OK || !game->field_done)
        return status;
    if (scene_set_visible(&field->scene, field->ground, false) != SCENE_OK)
        return GPU_ERR_SCENE;
    if (!gpu_field_shadow(game, field->pass))
        return GPU_ERR_PICTURE;
    if (!gpu_field_solid(game, field->pass))
        return GPU_ERR_PICTURE;
    bool resident = gpu_field_resident(game, field, field->pass);
    printf("%s resident grass, streamed edits and disjoint ranges\n", resident ? "PASS" : "FAIL");
    if (!resident)
        return GPU_ERR_PICTURE;
    gpu_field_deinit(game);
    printf("PASS grass field\n");
    return GPU_OK;
}

void gpu_field_deinit(game_t *game)
{
    if (!game || !game->field)
        return;
    grass_deinit(&game->field->grass);
    mesh_deinit(&game->field->mesh);
    free(game->field);
    game->field = NULL;
}

static gpu_status_t gpu_field_start(game_t *game)
{
    assert(game && !game->field);
    terrain_t terrain = {0};
    mesh_cpu_t cpu = {0};
    game->field = calloc(1, sizeof(*game->field));
    if (game->field == NULL)
        return GPU_ERR_ALLOC;
    bool ready = gpu_field_init(game->field, &terrain, &cpu);
    mesh_cpu_deinit(&cpu);
    terrain_deinit(&terrain);
    return ready ? gpu_field_run(game, game->field) : GPU_ERR_ASSET;
}

static bool gpu_field_init(gpu_field_t *field, terrain_t *terrain, mesh_cpu_t *cpu)
{
    assert(field && terrain && cpu);
    terrain_status_t flat = terrain_init_flat(terrain, FIELD_GRID, 1, 0);
    if (flat != TERRAIN_OK)
        return false;
    terrain_status_t built = terrain_build_mesh(terrain, cpu);
    if (built != TERRAIN_OK)
        return false;
    mesh_status_t uploaded = mesh_upload(&field->mesh, cpu);
    if (uploaded != MESH_OK)
        return false;
    render_status_t ready = grass_init(&field->grass);
    if (ready != RENDER_OK)
        return false;
    return gpu_field_cards() && gpu_field_scatter(field, terrain);
}

static bool gpu_field_cards(void)
{
    mesh_t mesh = {0};
    size_t bytes = 0;
    if (grass_upload_cards(NULL, &bytes, 1) != RENDER_ERR_ARG ||
        grass_upload_cards(&mesh, NULL, 1) != RENDER_ERR_ARG ||
        grass_upload_cards(&mesh, &bytes, 0) != RENDER_ERR_ARG ||
        grass_upload_cards(&mesh, &bytes, GRASS_MAX_CARDS + 1) != RENDER_ERR_ARG)
        return false;
    static const size_t counts[] = {1, 12, GRASS_MAX_CARDS};
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
        size_t count = counts[i];
        if (grass_upload_cards(&mesh, &bytes, count) != RENDER_OK)
            return false;
        bool valid = mesh_is_live(mesh) && mesh.index_count == (int32_t)(6 * count) &&
                     bytes == count * (4 * sizeof(mesh_vertex_t) + 6 * sizeof(uint32_t)) &&
                     mesh.radius_m > 1.118f && mesh.radius_m < 1.119f;
        mesh_deinit(&mesh);
        if (!valid)
            return false;
    }
    return true;
}

static bool gpu_field_scatter(gpu_field_t *field, const terrain_t *terrain)
{
    assert(field && terrain);
    scatter_buffer_t buffer = {
        .instances = field->items, .capacity = FIELD_COUNT,
        .cells = field->cells, .cell_capacity = FIELD_CELLS
    };
    scatter_kind_t kind = {
        .seed = 31, .cell_side = FIELD_CELL, .density_m2 = 324, .min_gap_m = 0.02f,
        .min_up = 1, .max_up = 1, .min_scale = 0.075f, .max_scale = 0.13f,
        .tint = {.x = 0.48f, .y = 0.92f, .z = 0.23f}
    };
    scatter_status_t status = scatter_generate(&buffer, terrain, kind);
    if (status != SCATTER_OK ||
        buffer.count != FIELD_COUNT || buffer.cell_count != FIELD_CELLS)
        return false;
    field->batch = (render_batch_t){
        .mesh = field->grass.mesh, .texture = field->grass.texture, .grass = true,
        .material = {
            .tint = {.x = 1, .y = 1, .z = 1}, .blend = SCENE_CUTOUT, .cutoff = GRASS_CUTOFF
        },
        .max_distance_m = FIELD_MAX_DISTANCE_M, .instances = field->items, .count = buffer.count,
        .cells = field->cells, .cell_count = buffer.cell_count
    };
    return true;
}

static gpu_status_t gpu_field_run(game_t *game, gpu_field_t *field)
{
    assert(game && field);
    field->scene = game->scene;
    scene_t *scene = &field->scene;
    scene_status_t status = scene_resolve_ref(scene, &field->ground, game->ground);
    if (status != SCENE_OK)
        return GPU_ERR_SCENE;
    status = scene_set_drawable(scene, field->ground, field->mesh, game->white);
    if (status != SCENE_OK)
        return GPU_ERR_SCENE;
    field->pass = (render_pass_t){
        .camera = &game->camera, .scene = scene, .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT,
        .env = {
            .light_dir = {.x = 1, .y = -1, .z = -0.4f}, .ambient = 0.23f,
            .sun_color = {1, 1, 1}, .sun_intensity = 0.77f, .exposure = 1, .tone = RENDER_TONE_NONE,
            .wind_dir = {.x = 1, .z = 0.4f}, .wind_strength_m = 0.65f, .wind_time_s = 0.25f
        },
        .batches = &field->batch, .batch_count = 1
    };
    return gpu_field_checks(game, field->pass);
}

static gpu_status_t gpu_field_invalid(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches);
    render_batch_t batch = *pass.batches;
    assert(batch.count && batch.cell_count > 1);
    pass.batches = &batch;
    batch.count--;
    render_status_t truncated = render_draw(&game->renderer, &pass);
    batch.count++;
    pass.env.wind_strength_m = -1;
    render_status_t negative = render_draw(&game->renderer, &pass);
    pass.env.wind_strength_m = 0;
    instance_cell_t cells[] = {batch.cells[0], batch.cells[1]};
    cells[1].first--;
    batch.cells = cells;
    batch.cell_count = sizeof(cells) / sizeof(cells[0]);
    render_status_t overlap = render_draw(&game->renderer, &pass);
    bool rejected = truncated == RENDER_ERR_ARG && negative == RENDER_ERR_ARG &&
                    overlap == RENDER_ERR_ARG;
    printf("%s truncated batch, negative wind and overlapping cells (%d, %d, %d)\n",
           rejected ? "PASS" : "FAIL", truncated, negative, overlap);
    return rejected ? GPU_OK : GPU_ERR_RENDER;
}

static gpu_status_t gpu_field_checks(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches);
    gpu_status_t validation = gpu_field_invalid(game, pass);
    if (validation != GPU_OK)
        return validation;
    bool motion = gpu_field_wind(game, pass);
    if (!motion)
        return GPU_ERR_PICTURE;
    pass.batch_count = 0;
    bool timed = gpu_field_time(game, pass);
    if (!timed)
        return GPU_ERR_RENDER;
    pass.batch_count = 1;
    timed = gpu_field_time(game, pass);
    if (!timed)
        return GPU_ERR_RENDER;
    bool spans = gpu_field_spans(game, pass);
    bool culled = gpu_field_empty(game, pass);
    return spans && culled ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_field_spans(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches && pass.batches->cell_count >= 3);
    render_batch_t split = *pass.batches;
    instance_cell_t cells[] = {split.cells[0], split.cells[2]};
    split.cells = cells;
    split.cell_count = sizeof(cells) / sizeof(cells[0]);
    pass.batches = &split;
    render_status_t drawn = render_draw(&game->renderer, &pass);
    const perf_render_t *stats = &game->renderer.stats;
    /* The ground and block take one draw each. Each cell needs a separate draw. */
    return drawn == RENDER_OK && stats->cells_visible == split.cell_count &&
           stats->instances_drawn == split.cell_count * FIELD_CELL * FIELD_CELL &&
           stats->draw_calls == 2 + split.cell_count + GPU_OUTPUT_DRAWS;
}

static gpu_status_t gpu_field_rotation(game_t *game, gpu_field_t *field)
{
    assert(game && field && !game->field_done);
    render_batch_t split = field->batch;
    instance_cell_t cells[RENDER_UPLOAD_SLOTS + 1] = {0};
    size_t shift = field->frames ? 1 : 0;
    split.cells = cells;
    split.cell_count = RENDER_UPLOAD_SLOTS + 1 - shift;
    for (size_t i = 0; i < split.cell_count; ++i)
        cells[i] = field->cells[2 * i + shift];
    uint64_t rotations = 0;
    if (!gpu_field_uploads(game, field->pass, split, &rotations) || !render_device_is_ok())
        return GPU_ERR_PICTURE;
    field->frames++;
    /* WebGL may first signal a fence after returning to the browser event loop. */
    if (field->frames > 1 && rotations) {
        game->field_done = true;
        printf("PASS grass reused %" PRIu64 " upload slots on frame %zu\n", rotations,
               field->frames);
        return GPU_OK;
    }
    if (field->frames < FIELD_REUSE_LIMIT)
        return GPU_OK;
    fprintf(stderr, "FAIL no upload slot reused in %zu grass frames\n", field->frames);
    return GPU_ERR_RUN;
}

static bool gpu_field_uploads(game_t *game, render_pass_t pass, render_batch_t split,
                              uint64_t *out_rotations)
{
    assert(game && split.cells && !split.rotate_uploads && out_rotations);
    pass.batches = &split;
    if (!gpu_field_frame(game, &pass, &game->baseline))
        return false;
    perf_render_t before = game->renderer.stats;
    split.rotate_uploads = true;
    if (split.cell_count > RENDER_UPLOAD_SLOTS && !gpu_field_disabled(game, &pass))
        return false;
    if (!gpu_field_frame(game, &pass, &game->candidate))
        return false;
    perf_render_t after = game->renderer.stats;
    if (split.cell_count > RENDER_UPLOAD_SLOTS &&
        (after.stream_rotations != RENDER_UPLOAD_SLOTS || after.stream_fallbacks != 1))
        return false;
    if (before.stream_rotations || before.stream_fallbacks ||
        before.stream_bytes != after.stream_bytes || before.draw_calls != after.draw_calls ||
        after.stream_rotations + after.stream_fallbacks != split.cell_count ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0)
        return false;
    /* An ordinary draw must restore both attributes after the last rotated span. */
    split.rotate_uploads = false;
    if (!gpu_field_frame(game, &pass, &game->candidate) ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0)
        return false;
    *out_rotations = after.stream_rotations;
    return true;
}

static bool gpu_field_disabled(game_t *game, const render_pass_t *pass)
{
    assert(game && pass && pass->batches && pass->batches->rotate_uploads);
    render_upload_pool_t *pool = &game->renderer.instances.uploads;
    bool disabled = pool->disabled;
    pool->disabled = true;
    bool drawn = gpu_field_frame(game, pass, &game->candidate);
    pool->disabled = disabled;
    const perf_render_t *stats = &game->renderer.stats;
    return drawn && !stats->stream_rotations &&
           stats->stream_fallbacks == pass->batches->cell_count &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static bool gpu_field_solid(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches);
    render_batch_t batch = *pass.batches;
    pass.batches = &batch;
    batch.grass = false;
    batch.material.cutoff = 0;
    batch.material.fog_per_m = 0.02f;
    batch.material.tint = vec_make(0.8f, 1, 0.6f);
    pass.env.fog_color = vec_make(0.1f, 0.2f, 0.4f);
    if (!gpu_field_frame(game, &pass, &game->baseline))
        return false;
    batch.material.blend = SCENE_OPAQUE;
    if (!gpu_field_frame(game, &pass, &game->candidate))
        return false;
    bool matched = !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
    batch.material.blend = SCENE_CUTOUT;
    batch.material.cutoff = GRASS_CUTOFF;
    if (!gpu_field_frame(game, &pass, &game->candidate))
        return false;
    bool clipped = memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0;
    printf("%s opaque prop parity and cutout restoration\n", matched && clipped ? "PASS" : "FAIL");
    return matched && clipped;
}

static bool gpu_field_resident(game_t *game, gpu_field_t *field, render_pass_t pass)
{
    assert(game && field && pass.batches == &field->batch);
    render_resident_t resident = {0};
    render_status_t uploaded = render_resident_init(&resident, pass.batches);
    if (uploaded != RENDER_OK)
        return false;
    bool guarded = gpu_field_mismatch(game, pass, &resident);
    bool bounded = gpu_field_bounds(&resident, field->items);
    bool matched = gpu_field_mixed(game, field, pass, &resident);
    render_resident_deinit(&resident);
    render_batch_t stale = field->batch;
    stale.instances = NULL;
    stale.resident = &resident;
    pass.batches = &stale;
    render_status_t drawn = render_draw(&game->renderer, &pass);
    render_status_t released = render_resident_update(&resident, 0, field->items, 1);
    return guarded && bounded && matched && drawn == RENDER_ERR_ARG &&
           released == RENDER_ERR_ARG && render_device_is_ok();
}

static bool gpu_field_mixed(game_t *game, gpu_field_t *field, render_pass_t pass,
                            render_resident_t *resident)
{
    assert(game && field && resident);
    render_batch_t original = field->batch;
    render_batch_t batches[] = {original, original, original};
    pass.batches = batches;
    pass.batch_count = sizeof(batches) / sizeof(batches[0]);
    const instance_cell_t *cells = field->cells;
    instance_cell_t split[] = {cells[0], cells[FIELD_TAIL_START - 1]};
    batches[0].cells = split;
    batches[0].cell_count = sizeof(split) / sizeof(split[0]);
    batches[1].cells = cells + 1;
    batches[1].cell_count = FIELD_TAIL_START - batches[0].cell_count;
    batches[FIELD_LAST_BATCH].cells = cells + FIELD_TAIL_START;
    batches[FIELD_LAST_BATCH].cell_count = FIELD_CELLS - FIELD_TAIL_START;
    /* Only the middle draw should pick up CPU edits made after upload. */
    for (size_t i = cells[1].first; i < cells[FIELD_TAIL_START - 1].first; ++i)
        field->items[i].tint = vec_make(1, 0, 0);
    if (!gpu_field_frame(game, &pass, &game->baseline))
        return false;
    for (size_t i = 0; i < FIELD_COUNT; ++i)
        field->items[i].tint = vec_make(1, 0, 0);
    batches[0].instances = NULL;
    batches[0].resident = resident;
    batches[FIELD_LAST_BATCH].instances = NULL;
    batches[FIELD_LAST_BATCH].resident = resident;
    /* The second view must reset the cached offset to zero after the final span. */
    for (size_t i = 0; i <= 1; ++i) {
        if (!gpu_field_frame(game, &pass, &game->candidate))
            return false;
        if (memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
            return false;
    }
    return game->renderer.stats.instances_drawn == FIELD_COUNT &&
           gpu_field_update(game, pass, &batches[1], resident);
}

static bool gpu_field_update(game_t *game, render_pass_t pass, render_batch_t *middle,
                             render_resident_t *resident)
{
    assert(game && middle && middle->cell_count && resident);
    const instance_t *items = middle->instances;
    size_t first = middle->cells[0].first;
    instance_cell_t last = middle->cells[middle->cell_count - 1];
    size_t count = last.first + last.count - first;
    middle->instances = NULL;
    middle->resident = resident;
    /* The untouched snapshot must differ from the streamed red centre. */
    bool captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured || !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return false;
    render_status_t changed = render_resident_update(resident, first, items + first, count);
    if (changed != RENDER_OK)
        return false;
    captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured || memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return false;
    /* Replacing every record now turns both neighbouring spans red as well. */
    if (render_resident_update(resident, 0, items, resident->count) != RENDER_OK ||
        !gpu_field_frame(game, &pass, &game->candidate) ||
        !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return false;
    /* Replay the same spans from the CPU to verify every replacement. */
    render_batch_t batches[] = {pass.batches[0], *middle, pass.batches[FIELD_LAST_BATCH]};
    for (size_t i = 0; i < pass.batch_count; ++i) {
        batches[i].resident = NULL;
        batches[i].instances = items;
    }
    pass.batches = batches;
    return gpu_field_frame(game, &pass, &game->baseline) &&
           !memcmp(&game->baseline, &game->candidate, sizeof(game->baseline));
}

static bool gpu_field_bounds(render_resident_t *resident, const instance_t *items)
{
    assert(resident && items);
    render_status_t missing = render_resident_update(resident, 0, NULL, 1);
    render_status_t empty = render_resident_update(resident, 0, items, 0);
    render_status_t past = render_resident_update(resident, resident->count, items, 1);
    render_status_t offset = render_resident_update(resident, SIZE_MAX, items, 1);
    render_status_t oversized = render_resident_update(resident, 1, items, SIZE_MAX);
    return missing == RENDER_ERR_ARG && empty == RENDER_ERR_ARG && past == RENDER_ERR_ARG &&
           offset == RENDER_ERR_ARG && oversized == RENDER_ERR_ARG;
}

static bool gpu_field_mismatch(game_t *game, render_pass_t pass, render_resident_t *resident)
{
    assert(game && pass.batches && resident);
    render_batch_t batch = *pass.batches;
    pass.batches = &batch;
    batch.resident = resident;
    render_status_t ambiguous = render_draw(&game->renderer, &pass);
    batch.instances = NULL;
    batch.count++;
    render_status_t oversized = render_draw(&game->renderer, &pass);
    batch.count--;
    batch.mesh.index_count++;
    render_status_t wrong_mesh = render_draw(&game->renderer, &pass);
    return ambiguous == RENDER_ERR_ARG && oversized == RENDER_ERR_ARG &&
           wrong_mesh == RENDER_ERR_ARG;
}

static bool gpu_field_empty(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches);
    render_batch_t distant = *pass.batches;
    distant.max_distance_m = 1;
    pass.batches = &distant;
    render_pass_t empty = pass;
    empty.batch_count = 0;
    bool captured = gpu_field_frame(game, &empty, &game->baseline);
    if (!captured)
        return false;
    perf_render_t before = game->renderer.stats;
    captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured)
        return false;
    perf_render_t after = game->renderer.stats;
    printf("Culled field programs %" PRIu64 "/%" PRIu64 ", textures %" PRIu64 "/%" PRIu64 "\n",
           before.program_binds, after.program_binds, before.texture_binds, after.texture_binds);
    if (after.instances_drawn || after.cells_visible || after.draw_calls != before.draw_calls ||
        after.triangles != before.triangles || after.program_binds != before.program_binds ||
        after.texture_binds != before.texture_binds ||
        memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0)
        return false;
    return true;
}

static bool gpu_field_frame(game_t *game, const render_pass_t *pass, gpu_frame_t *out)
{
    assert(game && pass && out);
    render_status_t drawn = render_draw(&game->renderer, pass);
    if (drawn != RENDER_OK)
        return false;
    return render_read_rgba((uint8_t *)out->pixels, GPU_WIDTH, GPU_HEIGHT) == RENDER_OK;
}

static bool gpu_field_wind(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches);
    bool captured = gpu_field_frame(game, &pass, &game->baseline);
    if (!captured)
        return false;
    perf_render_t stats = game->renderer.stats;
    printf("Grass %" PRIu64 " instances %" PRIu64 " cells %" PRIu64 " draws %" PRIu64
           " triangles\n", stats.instances_drawn, stats.cells_visible, stats.draw_calls,
           stats.triangles);
    if (stats.instances_drawn != FIELD_COUNT || stats.cells_visible != FIELD_CELLS ||
        stats.stream_bytes != FIELD_COUNT * sizeof(instance_t) ||
        stats.draw_calls > FIELD_DRAW_LIMIT || stats.triangles != FIELD_EXPECTED_TRIANGLES)
        return false;
    pass.env.wind_time_s += 1;
    captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured)
        return false;
    size_t changed = 0;
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        if (memcmp(game->baseline.pixels[i], game->candidate.pixels[i], GPU_RGBA))
            changed++;
    }
    pass.env.wind_time_s -= 1;
    captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured)
        return false;
    bool repeat = memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) == 0;
    printf("Grass wind changed %zu pixels, same phase identical %d\n", changed, (int)repeat);
    return changed > 0 && repeat;
}

static bool gpu_field_shadow(game_t *game, render_pass_t pass)
{
    assert(game && pass.batches);
    bool captured = gpu_field_frame(game, &pass, &game->baseline);
    if (!captured)
        return false;
    pass.env.shadow = (shadow_cfg_t){.radius_m = 12, .strength = 0.8f, .bias = 0.00005f};
    captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured)
        return false;
    size_t darker = 0;
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        const uint8_t *p = game->baseline.pixels[i];
        if (p[1] > p[0] && p[1] > game->candidate.pixels[i][1])
            darker++;
    }
    printf("Grass shadow darkened %zu green pixels, %" PRIu64 " draws\n",
           darker, game->renderer.stats.draw_calls);
    if (!darker)
        return false;
    pass.env.shadow.filtered = true;
    captured = gpu_field_frame(game, &pass, &game->candidate);
    if (!captured)
        return false;
    /* Only the block enters the shadow map. Colour draws are the block and the grass. */
    return game->renderer.stats.draw_calls == 3 + GPU_OUTPUT_DRAWS &&
           memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)) != 0;
}

static bool gpu_field_time(game_t *game, render_pass_t pass)
{
    assert(game != NULL);
    bool warm = gpu_field_frame(game, &pass, &game->candidate);
    if (!warm)
        return false;
    uint64_t start = host_ticks_ns();
    for (size_t i = 0; i < FIELD_FRAMES; i++) {
        pass.env.wind_time_s += FIELD_STEP_S;
        render_status_t drawn = render_draw(&game->renderer, &pass);
        if (drawn != RENDER_OK)
            return false;
    }
    uint8_t *pixels = (uint8_t *)game->candidate.pixels;
    render_status_t readback = render_read_rgba(pixels, GPU_WIDTH, GPU_HEIGHT);
    if (readback != RENDER_OK)
        return false;
    uint64_t elapsed = host_ticks_ns() - start;
    printf("Grass %s %d frames mean %.6f ms (one final readback, no swap)\n",
           pass.batch_count ? "on" : "off", FIELD_FRAMES,
           (double)elapsed / (FIELD_NS_PER_MS * (double)FIELD_FRAMES));
    return true;
}
