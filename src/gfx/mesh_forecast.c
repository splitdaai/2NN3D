/* mesh_forecast.c: stage decoded pages for upcoming frusta outside the demand mailbox. */

#include <assert.h>
#include <stdlib.h>

#include "mesh_forecast.h"

enum { FORECAST_CAPACITY = 2 };

/* A failed speculative read occupies its slot until the hint changes. This never
 * marks a page failed for an actual draw. SIZE_MAX denotes an unassigned slot. */
typedef struct {
    size_t page;
    mesh_cpu_t cpu;
} forecast_slot_t;

struct mesh_forecast {
    const mesh_cache_t *cache;
    const mesh_page_t *pages;
    mesh_worker_t *reader;
    camera_forecast_t path;
    nn_ref_t camera;
    size_t candidates[FORECAST_CAPACITY];
    size_t count;
    forecast_slot_t slots[FORECAST_CAPACITY];
    size_t active;
    bool canceled;
};

/* Build hints only from future visibility, never from off-screen shadow casters. */
static mesh_status_t forecast_collect(mesh_forecast_t *state, const render_pass_t *pass,
                                       uint64_t now_ns, float horizon_s);

/* Collect at most two distinct missing pages, nearest sample first. */
static void forecast_select(mesh_forecast_t *state, const scene_t *scene, const draw_view_t *view);

/* True if the requested slot is present in this frame's predicted set. */
static bool forecast_has_page(const mesh_forecast_t *state, size_t page);

/* Release stale CPU data. Cancel stale reads without waiting for their completion. */
static void forecast_retire(mesh_forecast_t *state);

/* Accept at most one decoded mesh, subject to the CPU staging limit. */
static void forecast_complete(mesh_forecast_t *state);

/* Select a new optional read for an unused staging slot. */
static void forecast_submit(mesh_forecast_t *state);

/* Return the matching storage or NULL if the page has no slot. */
static forecast_slot_t *forecast_find(mesh_forecast_t *state, size_t page);

/* Total vertex and index payload of an owned decode. */
static size_t forecast_size(const mesh_cpu_t *cpu);

/* Count retained payload separately from the stream's GPU residency. */
static size_t forecast_retained(const mesh_forecast_t *state);

mesh_status_t mesh_forecast_create(mesh_forecast_t **out, const mesh_cache_t *cache,
                                    const mesh_page_t *pages)
{
    assert(out && !*out);
    assert(cache && pages);
    mesh_forecast_t *state = calloc(1, sizeof(*state));
    if (!state)
        return MESH_ERR_ALLOC;
    state->reader = mesh_worker_create();
    if (!state->reader) {
        free(state);
        return MESH_ERR_WORKER;
    }
    state->cache = cache;
    state->pages = pages;
    state->active = SIZE_MAX;
    for (size_t i = 0; i < FORECAST_CAPACITY; ++i)
        state->slots[i].page = SIZE_MAX;
    *out = state;
    return MESH_OK;
}

mesh_forecast_frame_t mesh_forecast_step(mesh_forecast_t *state, const render_pass_t *pass,
                                         uint64_t now_ns, float horizon_s)
{
    assert(state && pass);
    assert(pass->camera && pass->scene);
    state->count = 0;
    /* A hit queued behind today's upload takes precedence over fresh predictions. */
    for (size_t i = 0; i < FORECAST_CAPACITY; ++i) {
        size_t page = state->slots[i].page;
        if (state->slots[i].cpu.vertices && state->pages[page].wanted &&
            !state->pages[page].failed && !mesh_is_live(mesh_cache_get(state->cache, page)))
            state->candidates[state->count++] = page;
    }
    mesh_status_t status = forecast_collect(state, pass, now_ns, horizon_s);
    if (status != MESH_OK) {
        state->count = 0;
        state->path.primed = false;
    }
    forecast_retire(state);
    forecast_complete(state);
    forecast_submit(state);
    return (mesh_forecast_frame_t){
        .status = status, .prepared_bytes = forecast_retained(state),
        .pending = state->active != SIZE_MAX
    };
}

bool mesh_forecast_take(mesh_forecast_t *state, mesh_cpu_t *out, size_t page)
{
    assert(!out || !out->vertices);
    assert(page != SIZE_MAX);
    if (!state)
        return false;
    forecast_slot_t *ready = forecast_find(state, page);
    if (!ready || !ready->cpu.vertices)
        return false;
    if (!out)
        return true;
    *out = ready->cpu;
    *ready = (forecast_slot_t){.page = SIZE_MAX};
    return true;
}

void mesh_forecast_destroy(mesh_forecast_t *state)
{
    if (!state)
        return;
    mesh_worker_destroy(state->reader);
    for (size_t i = 0; i < FORECAST_CAPACITY; ++i)
        mesh_cpu_deinit(&state->slots[i].cpu);
    free(state);
}

static mesh_status_t forecast_collect(mesh_forecast_t *state, const render_pass_t *pass,
                                       uint64_t now_ns, float horizon_s)
{
    assert(state && pass && pass->camera && pass->scene);
    assert(pass->height_px > 0 && pass->width_px > 0);
    nn_ref_t eye = pass->camera->node;
    if (eye.slot != state->camera.slot || eye.generation != state->camera.generation)
        state->path.primed = false;
    state->camera = eye;
    size_t index = NN_NONE;
    mat4_t world = {0};
    if (scene_resolve_ref(pass->scene, &index, eye) != SCENE_OK ||
        scene_world(pass->scene, &world, index) != SCENE_OK ||
        camera_forecast(&state->path, world, now_ns, horizon_s) != CAMERA_OK)
        return MESH_ERR_ARG;
    if (!state->path.count)
        return MESH_OK;
    float aspect = (float)pass->width_px / (float)pass->height_px;
    draw_view_t view = {
        .height_px = pass->height_px, .wind_dir = pass->env.wind_dir,
        .wind_strength_m = pass->env.wind_strength_m, .wind_time_s = pass->env.wind_time_s
    };
    if (camera_projection(pass->camera, &view.projection, aspect) != CAMERA_OK)
        return MESH_ERR_ARG;
    for (size_t i = 0; i < state->path.count && state->count < FORECAST_CAPACITY; ++i) {
        view.view = state->path.views[i];
        forecast_select(state, pass->scene, &view);
    }
    return MESH_OK;
}

static void forecast_select(mesh_forecast_t *state, const scene_t *scene, const draw_view_t *view)
{
    assert(state && scene && view);
    assert(scene->count <= SCENE_MAX_NODES);
    for (size_t i = 0; i < scene->count && state->count < FORECAST_CAPACITY; ++i) {
        const scene_node_t *node = &scene->nodes[i];
        if (!node->occupied || !node->detail || node->detail->cache != state->cache)
            continue;
        const scene_detail_t *detail = node->detail;
        size_t level = draw_preview_level(node, view);
        if (level == SCENE_MAX_LODS || level >= detail->count)
            continue;
        size_t page = detail->levels[level].slot;
        if (page >= state->cache->count || state->pages[page].wanted ||
            mesh_is_live(mesh_cache_get(state->cache, page)) || forecast_has_page(state, page))
            continue;
        state->candidates[state->count++] = page;
    }
}

static bool forecast_has_page(const mesh_forecast_t *state, size_t page)
{
    assert(state && state->count <= FORECAST_CAPACITY);
    for (size_t i = 0; i < state->count; ++i) {
        if (state->candidates[i] == page)
            return true;
    }
    return false;
}

static void forecast_retire(mesh_forecast_t *state)
{
    assert(state && state->reader);
    assert(state->active == SIZE_MAX || state->active < state->cache->count);
    for (size_t i = 0; i < FORECAST_CAPACITY; ++i) {
        forecast_slot_t *slot = &state->slots[i];
        if (slot->page != SIZE_MAX && !forecast_has_page(state, slot->page)) {
            mesh_cpu_deinit(&slot->cpu);
            slot->page = SIZE_MAX;
        }
    }
    if (state->active != SIZE_MAX && !state->canceled && !forecast_has_page(state, state->active)) {
        mesh_worker_cancel(state->reader);
        state->canceled = true;
    }
}

static void forecast_complete(mesh_forecast_t *state)
{
    assert(state && state->reader);
    if (state->active == SIZE_MAX)
        return;
    mesh_cpu_t cpu = {0};
    mesh_status_t status = MESH_OK;
    if (!mesh_worker_take(state->reader, &cpu, &status))
        return;
    if (!state->canceled) {
        forecast_slot_t *slot = forecast_find(state, SIZE_MAX);
        assert(slot && forecast_has_page(state, state->active));
        slot->page = state->active;
        size_t available = state->cache->budget_bytes - forecast_retained(state);
        if (status == MESH_OK && forecast_size(&cpu) <= available) {
            slot->cpu = cpu;
            cpu = (mesh_cpu_t){0};
        }
    }
    mesh_cpu_deinit(&cpu);
    state->active = SIZE_MAX;
}

static void forecast_submit(mesh_forecast_t *state)
{
    assert(state && state->reader);
    assert(state->count <= FORECAST_CAPACITY);
    if (state->active != SIZE_MAX)
        return;
    for (size_t i = 0; i < state->count; ++i) {
        size_t page = state->candidates[i];
        if (forecast_find(state, page))
            continue;
        state->active = page;
        state->canceled = false;
        mesh_worker_submit(state->reader, &state->pages[page].file);
        return;
    }
}

static forecast_slot_t *forecast_find(mesh_forecast_t *state, size_t page)
{
    assert(state);
    for (size_t i = 0; i < FORECAST_CAPACITY; ++i) {
        if (state->slots[i].page == page)
            return &state->slots[i];
    }
    return NULL;
}

static size_t forecast_size(const mesh_cpu_t *cpu)
{
    assert(cpu);
    return cpu->vertex_count * sizeof(*cpu->vertices) + cpu->index_count * sizeof(*cpu->indices);
}

static size_t forecast_retained(const mesh_forecast_t *state)
{
    assert(state);
    size_t bytes = 0;
    for (size_t i = 0; i < FORECAST_CAPACITY; ++i)
        bytes += forecast_size(&state->slots[i].cpu);
    return bytes;
}
