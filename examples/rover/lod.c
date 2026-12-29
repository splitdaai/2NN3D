/* lod.c: repeat the same camera path without simulation, input or saved settings. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "lod.h"
#include "nn3d/host.h"
#include "nn3d/perf.h"

enum {
    LOD_WARMUP = 12,
    LOD_SAMPLES = PERF_FRAME_CAPACITY,
    LOD_P95 = (LOD_SAMPLES * 95 + 99) / 100 - 1
};

static const double LOD_HITCH_MULTIPLE = 2;
static const float LOD_NEAR_M = 2;
static const float LOD_FAR_M = 25;
static const vec3_t LOD_PATH = {.x = 0.35f, .y = 0.27f, .z = 1};

struct lod {
    rover_t *rover;
    nn_ref_t target;
    perf_t perf;
    uint64_t triangles;
    size_t levels[SCENE_MAX_LODS];
    size_t warmup;
    size_t hold;
    int32_t width_px;
    int32_t height_px;
};

/* Find the first fixed crate in a live course and detach the chase camera. */
static lod_status_t lod_setup(lod_t *run);

/* Advance by frame index so slow devices and held frames traverse identical history. */
static lod_status_t lod_draw(lod_t *run);

/* Reject a missing target rather than reporting a faster empty run. */
static bool lod_is_visible(const draw_queue_t *queue, size_t node);

/* Print the completed callback intervals, including swap and the next display wait. */
static lod_status_t lod_report(const lod_t *run);

lod_status_t lod_create(lod_t **out, rover_t *rover, size_t hold)
{
    if (!out)
        return LOD_ERR_ARG;
    *out = NULL;
    if (!rover || !rover->window || (hold != NN_NONE && hold >= LOD_SAMPLES))
        return LOD_ERR_ARG;
    lod_t *run = calloc(1, sizeof(*run));
    if (!run)
        return LOD_ERR_ALLOC;
    run->rover = rover;
    run->hold = hold;
    run->warmup = LOD_WARMUP;
    perf_status_t perf = perf_init(&run->perf, LOD_SAMPLES, LOD_HITCH_MULTIPLE);
    lod_status_t status = lod_setup(run);
    if (perf != PERF_OK || status != LOD_OK) {
        free(run);
        return LOD_ERR_SCENE;
    }
    *out = run;
    return LOD_OK;
}

lod_status_t lod_frame(lod_t *run)
{
    if (!run)
        return LOD_ERR_ARG;
    uint64_t now = host_ticks_ns();
    rover_t *rover = run->rover;
    if (input_has_quit(&rover->input) || input_is_pressed(&rover->input, DEMO_ACTION_QUIT))
        return LOD_DONE;
    int32_t width = 0;
    int32_t height = 0;
    window_drawable_size(rover->window, &width, &height);
    if (width != run->width_px || height != run->height_px)
        return LOD_ERR_FRAME;
    perf_t *perf = &run->perf;
    if (perf->recording) {
        perf_status_t ended = perf_frame_end(perf, now, 0, rover->renderer.stats);
        if (ended != PERF_OK)
            return LOD_ERR_FRAME;
        if (perf->count == LOD_SAMPLES)
            return lod_report(run);
    }
    if (run->warmup > 0) {
        --run->warmup;
    } else if (perf->count != run->hold) {
        perf_status_t started = perf_frame_begin(perf, now);
        if (started != PERF_OK)
            return LOD_ERR_FRAME;
    }
    return lod_draw(run);
}

void lod_destroy(lod_t *run)
{
    free(run);
}

static lod_status_t lod_setup(lod_t *run)
{
    assert(run && run->rover);
    rover_t *rover = run->rover;
    demo_t *demo = &rover->demo;
    window_drawable_size(rover->window, &run->width_px, &run->height_px);
    if (run->width_px <= 0 || run->height_px <= 0)
        return LOD_ERR_SCENE;
    for (size_t i = 0; i < demo->course.prop_count; ++i) {
        const course_prop_t *prop = &demo->course.props[i];
        if (prop->skin != COURSE_SKIN_CRATE || prop->dynamic)
            continue;
        size_t node = demo->props[i].node;
        scene_status_t saved = scene_capture_ref(&rover->scene, &run->target, node);
        if (saved != SCENE_OK)
            return LOD_ERR_SCENE;
        demo->show_queue = true;
        demo_status_t detached = demo_set_chase(demo, false);
        return detached == DEMO_OK ? LOD_OK : LOD_ERR_SCENE;
    }
    return LOD_ERR_SCENE;
}

static lod_status_t lod_draw(lod_t *run)
{
    assert(run && run->rover);
    assert(run->perf.count < LOD_SAMPLES);
    rover_t *rover = run->rover;
    scene_t *scene = &rover->scene;
    size_t node = NN_NONE;
    scene_status_t resolved = scene_resolve_ref(scene, &node, run->target);
    if (resolved != SCENE_OK)
        return LOD_ERR_SCENE;
    vec3_t centre = {0};
    scene_status_t read = scene_world_position(scene, &centre, node);
    if (read != SCENE_OK)
        return LOD_ERR_SCENE;
    float t = (float)run->perf.count / (float)(LOD_SAMPLES - 1);
    float distance_m = LOD_NEAR_M + (LOD_FAR_M - LOD_NEAR_M) * t;
    vec3_t eye = vec_add(centre, vec_scale(LOD_PATH, distance_m));
    mat4_t world = {0};
    mat_status_t aimed = mat_camera_world(&world, eye, centre, vec_up());
    if (aimed != MAT_OK)
        return LOD_ERR_SCENE;
    scene_status_t moved = scene_set_local(scene, rover->demo.camera_node, world);
    if (moved != SCENE_OK)
        return LOD_ERR_SCENE;
    scene_update(scene);
    rover_status_t drawn = rover_draw(rover, false);
    if (drawn != ROVER_OK || !lod_is_visible(&rover->renderer.queue, node))
        return LOD_ERR_FRAME;
    if (run->perf.recording) {
        ++run->levels[rover->renderer.queue.history[node].level];
        run->triangles += rover->renderer.stats.triangles;
    }
    window_swap(rover->window);
    return LOD_OK;
}

static bool lod_is_visible(const draw_queue_t *queue, size_t node)
{
    assert(queue && node < SCENE_MAX_NODES);
    for (size_t i = 0; i < queue->count; ++i) {
        const draw_entry_t *entry = &queue->entries[i];
        if (entry->node == node && entry->visible)
            return true;
    }
    return false;
}

static lod_status_t lod_report(const lod_t *run)
{
    assert(run && run->perf.count == LOD_SAMPLES);
    perf_summary_t summary = {0};
    perf_status_t status = perf_summarize(&run->perf, &summary);
    if (status != PERF_OK)
        return LOD_ERR_FRAME;
    const rover_t *rover = run->rover;
    const char *preset = rover->lean_lod ? "lean" : "full";
    if (rover->stream_lod)
        preset = rover->lean_lod ? "stream-lean" : "stream";
    int written = printf("LOD %s cap=%zu size=%" PRId32 "x%" PRId32
                         " frames=%zu triangles=%" PRIu64 " median_ns=%.1f p95_ns=%" PRIu64
                         " fine=%zu trim=%zu box=%zu\n",
                         preset, rover->crate_detail.finest,
                         run->width_px, run->height_px, run->perf.count, run->triangles,
                         summary.median_ns, run->perf.sorted_ns[LOD_P95],
                         run->levels[ROVER_LOD_FINE], run->levels[ROVER_LOD_TRIM],
                         run->levels[ROVER_LOD_BOX]);
    return written < 0 ? LOD_ERR_FRAME : LOD_DONE;
}
