/* Exercise the production instance pass in the same browser framebuffer as the JS engines. */
#include <stdlib.h>
#include <string.h>

#include "nn3d/mesh_gpu.h"
#include "render_instances.h"

enum { BENCH_BATCHES = 64 };

typedef struct {
    uint32_t vertices;
    uint32_t indices;
    uint32_t instances;
    uint32_t dynamic;
    uint32_t tint_only;
} bench_counts_t;

static renderer_t renderer;
static render_pass_t pass;
static appearance_t appearance;
static render_batch_t batches[BENCH_BATCHES];
static instance_cell_t cells[BENCH_BATCHES];
static texture_t white;

#ifdef BENCH_GRIT_SIZE
static texture_t grit;
#endif

/* Register the next draw after either mesh upload path has succeeded. */
static int bench_store(const bench_counts_t *counts, instance_t *instances);

#ifndef BENCH_STREAM
static render_resident_t resident[BENCH_BATCHES];
static const instance_t *streams[BENCH_BATCHES];

#ifdef BENCH_SPLIT_TINTS
static render_tints_t colors[BENCH_BATCHES];
static vec3_t *scratch[BENCH_BATCHES];

/* Keep the JS input identical for each adapter and include repacking in the timed work. */
static bool bench_upload_tints(size_t i, size_t first, size_t count);
#endif

/* Each pair describes the changed half-open interval since the last draw. */
static bool bench_update(const uint32_t *ranges);
#endif

_Static_assert(sizeof(instance_t) == 8 * sizeof(float), "interleaved instance layout");

#ifdef BENCH_GRIT_SIZE
/* The runner checks the tile length before transferring the RGBA bytes. */
int bench_grit(const uint8_t *pixels)
{
    texture_rgba8_t image = {
        pixels, BENCH_GRIT_SIZE * BENCH_GRIT_SIZE * 4, BENCH_GRIT_SIZE, BENCH_GRIT_SIZE
    };
    return texture_upload_rgba(&grit, image, TEXTURE_SRGB) == TEXTURE_OK;
}
#endif

/* A fresh page owns a single workload and context until the page is closed. */
int bench_init(const float *settings)
{
    const uint8_t pixel[] = {255, 255, 255, 255};
    texture_rgba8_t image = {pixel, sizeof(pixel), 1, 1};
    if (texture_upload_rgba(&white, image, TEXTURE_SRGB) != TEXTURE_OK ||
        render_instances_init(&renderer.instances) != RENDER_OK)
        return 0;
    appearance = appearance_default();
    appearance.lighting.light_props = false;
    pass.appearance = &appearance;
    pass.batches = batches;
    pass.env.fog_color = vec_make(settings[0], settings[1], settings[2]);
    pass.env.sun_color = vec_make(settings[3], settings[4], settings[5]);
    pass.env.light_dir = vec_make(settings[6], settings[7], settings[8]);
    pass.env.ambient = settings[9];
    pass.env.sun_intensity = 1;
    for (size_t i = 0; i < BENCH_BATCHES; i++)
        batches[i].material.fog_per_m = settings[10];
    return 1;
}

static int bench_store(const bench_counts_t *counts, instance_t *instances)
{
    size_t i = pass.batch_count;
    render_batch_t *batch = batches + i;
    batch->texture = white;
#ifdef BENCH_GRIT_SIZE
    if (!counts->dynamic)
        batch->texture = grit;
#endif
    batch->material.tint = vec_make(1, 1, 1);
    batch->count = counts->instances;
    batch->instances = instances;
    /* One conservative cell covers the entire scene. All engines submit every instance. */
    cells[i] = (instance_cell_t){.count = batch->count, .radius_m = 1e6f, .max_scale = 1e6f};
    batch->cells = cells + i;
    batch->cell_count = 1;
#ifndef BENCH_STREAM
    if (counts->dynamic)
        streams[i] = instances;
    batch->resident = &resident[i];
#ifdef BENCH_SPLIT_TINTS
    if (counts->tint_only) {
        if (!counts->dynamic || render_tints_init(&colors[i], instances, batch->count) != RENDER_OK)
            return 0;
        scratch[i] = calloc(batch->count, sizeof(vec3_t));
        if (!scratch[i])
            return 0;
        batch->tints = &colors[i];
    }
#endif
    batch->instances = NULL;
#endif
    pass.batch_count++;
    return render_instances_validate(&pass) == RENDER_OK;
}

/* JS fills packed mesh and instance storage. Only GPU handles outlive the mesh upload. */
int bench_add(const bench_counts_t *counts, mesh_vertex_t *vertices, uint32_t *indices,
              instance_t *instances)
{
    size_t i = pass.batch_count;
    mesh_cpu_t cpu = {vertices, indices, counts->vertices, counts->indices};
    if (i >= BENCH_BATCHES)
        return 0;
#ifdef BENCH_STREAM
    if (mesh_upload(&batches[i].mesh, &cpu) != MESH_OK)
        return 0;
#else
    size_t count = counts->instances;
    if (render_resident_init_mesh(&resident[i], &cpu, instances, count) != RENDER_OK)
        return 0;
    batches[i].mesh = resident[i].mesh;
#endif
    return bench_store(counts, instances);
}

#ifndef BENCH_STREAM
static render_parts_t assembly;

/* Stream a shared-pose group one piece at a time. Only the largest piece needs staging. */
int bench_begin(size_t vertices, size_t indices)
{
    return pass.batch_count < BENCH_BATCHES &&
           render_parts_init(&assembly, vertices, indices) == RENDER_OK;
}

/* The part's display tint follows its unit scale. */
int bench_piece(const bench_counts_t *counts, mesh_vertex_t *vertices, uint32_t *indices,
                const instance_t *part)
{
    mesh_cpu_t mesh = {vertices, indices, counts->vertices, counts->indices};
    return render_parts_append(&assembly, &mesh, part->tint) == RENDER_OK;
}

/* Transfer the completed GPU storage to the resident batch. */
int bench_end(instance_t *root, uint32_t dynamic)
{
    size_t i = pass.batch_count;
    if (i >= BENCH_BATCHES || render_parts_finish(&assembly, &resident[i], root) != RENDER_OK)
        return 0;
    batches[i].mesh = resident[i].mesh;
    bench_counts_t counts = {.instances = 1, .dynamic = dynamic};
    return bench_store(&counts, root);
}

#ifdef BENCH_SPLIT_TINTS
static bool bench_upload_tints(size_t i, size_t first, size_t count)
{
    for (size_t j = 0; j < count; j++)
        scratch[i][j] = streams[i][first + j].tint;
    return render_tints_update(&colors[i], first, scratch[i], count) == RENDER_OK;
}
#endif

static bool bench_update(const uint32_t *ranges)
{
    for (size_t i = 0; i < pass.batch_count; i++) {
        size_t first = ranges[2*i];
        size_t end = ranges[2*i+1];
        if (end <= first)
            continue;
        if (!streams[i] || end > batches[i].count)
            return false;
#ifdef BENCH_SPLIT_TINTS
        if (batches[i].tints) {
            if (!bench_upload_tints(i, first, end - first))
                return false;
            continue;
        }
#endif
        const instance_t *data = streams[i] + first;
        if (render_resident_update(&resident[i], first, data, end - first) != RENDER_OK)
            return false;
    }
    return true;
}

#endif

/* Mirror the validation and submission performed by render_draw without the display pass. */
int bench_draw(const float *clip, const float *eye, const uint32_t *ranges)
{
    mat4_t vp;
    memcpy(vp.m, clip, sizeof(vp.m));
    render_day_view_t view = {.eye = vec_make(eye[0], eye[1], eye[2])};
    renderer.stats = (perf_render_t){0};
#ifdef BENCH_STREAM
    (void)ranges;
#else
    if (!bench_update(ranges))
        return 0;
#endif
    if (render_instances_validate(&pass) != RENDER_OK)
        return 0;
    render_instances_draw(&renderer, &pass, vp, &view);
#ifndef BENCH_STREAM
    /* A shader fallback is correct in a game but must not be timed as the requested path. */
#ifdef BENCH_GRIT_SIZE
    if (!renderer.instances.solid.shader.program)
        return 0;
#else
    if (renderer.instances.tried_faces)
        return renderer.instances.faces.shader.program && resident[0].using_faces;
    if (!renderer.instances.plain.shader.program)
        return 0;
#endif
#endif
    return 1;
}
