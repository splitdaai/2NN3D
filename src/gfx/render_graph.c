/* render_graph.c: plan the reachable display effects before allocating GPU targets. */

#include <assert.h>
#include <string.h>

#include "render_graph.h"

/* Stage references are one-based. Slot zero means no secondary dependency. */
enum {
    RENDER_GRAPH_SLOTS = RENDER_GAME_STAGES + 1,
    RENDER_EFFECT_SLOTS = RENDER_GRAPH_SLOTS + 1 /* Also allow an FXAA target. */
};
_Static_assert(RENDER_GAME_STAGES <= UINT8_MAX, "Stage numbers must fit a secondary input");

/* Slot zero is post_target. Subsequent slots are RGBA8 pool entries after bloom.
 * A slot can be overwritten only after the last draw sampling its current value. */
typedef struct {
    render_request_t outputs[RENDER_EFFECT_SLOTS];
    size_t last_read[RENDER_EFFECT_SLOTS];
    size_t count;
} render_stage_pool_t;

/* Number game draws from one. Record the last consumer of each logical colour. */
static void render_stage_lifetimes(size_t *last_read, const render_pass_t *pass);

/* Choose a compatible expired slot or return the append position in the borrowed plan. */
static size_t render_find_stage_slot(const render_stage_pool_t *pool, render_request_t request,
                                     size_t step);

/* Mark producers reachable from the final output of a validated borrowed pass. */
static void render_graph_mark(bool *live, const render_pass_t *pass);

void render_graph_compile(render_pass_t *pass, render_stage_t *scratch)
{
    assert(pass && scratch && pass->stage_count <= RENDER_GAME_STAGES);
    if (pass->stage_count == 0)
        return;
    assert(pass->stages && scratch != pass->stages);
    bool live[RENDER_GRAPH_SLOTS] = {false};
    render_graph_mark(live, pass);
    uint8_t slots[RENDER_GRAPH_SLOTS] = {0};
    size_t count = 0;
    for (size_t i = 1; i <= pass->stage_count; ++i) {
        if (!live[i])
            continue;
        render_stage_t stage = pass->stages[i - 1];
        assert(!stage.secondary || slots[stage.secondary]);
        stage.secondary = slots[stage.secondary];
        scratch[count++] = stage;
        slots[i] = (uint8_t)count;
    }
    pass->stages = scratch;
    pass->stage_count = count;
}

static void render_graph_mark(bool *live, const render_pass_t *pass)
{
    assert(live && pass && pass->stages);
    assert(pass->stage_count > 0 && pass->stage_count <= RENDER_GAME_STAGES);
    const render_post_t *final = pass->post;
    live[pass->stage_count] = !final || final->scene_sampler >= 0;
    /* Earlier references only, so a reverse walk visits every consumer before its inputs. */
    for (size_t i = pass->stage_count; i > 0; --i) {
        if (!live[i])
            continue;
        render_stage_t stage = pass->stages[i - 1];
        assert(stage.program && stage.secondary < i);
        if (stage.input == RENDER_PREVIOUS && stage.program->scene_sampler >= 0)
            live[i - 1] = true;
        if (stage.secondary)
            live[stage.secondary] = true;
    }
}

size_t render_count_stages(const render_pass_t *pass)
{
    assert(pass != NULL);
    return pass->stage_count + (pass->post != NULL);
}

render_request_t render_plan_target(const render_pass_t *pass, uint32_t divisor,
                                    bool floating)
{
    assert(pass != NULL && divisor > 0);
    return (render_request_t){
        .width_px = 1 + (pass->width_px - 1) / (int32_t)divisor,
        .height_px = 1 + (pass->height_px - 1) / (int32_t)divisor,
        .floating = floating
    };
}

size_t render_collect_stages(size_t *slots, render_request_t *requests,
                             const render_pass_t *pass)
{
    assert(slots && requests && pass && render_count_stages(pass));
    assert(pass->stage_count <= RENDER_GAME_STAGES);
    size_t last_read[RENDER_GRAPH_SLOTS] = {0};
    render_stage_lifetimes(last_read, pass);
    render_stage_pool_t pool = {.count = 1};
    pool.outputs[0] = render_plan_target(pass, 1, false);
    if (pass->fxaa) {
        pool.outputs[1] = pool.outputs[0];
        pool.count++;
    }
    pool.last_read[pool.count - 1] = last_read[0];
    const render_stage_t *stages = pass->stages;
    size_t count = render_count_stages(pass);
    for (size_t i = 0; i + 1 < count; i++) {
        render_request_t request = render_plan_target(pass, stages[i].divisor, false);
        size_t slot = pass->reuse_stage_targets ?
            render_find_stage_slot(&pool, request, i + 1) : pool.count;
        assert(slot < RENDER_EFFECT_SLOTS);
        if (slot == pool.count)
            pool.count++;
        pool.outputs[slot] = request;
        pool.last_read[slot] = last_read[i + 1];
        slots[i] = slot;
    }
    size_t used = pool.count - 1;
    memcpy(requests, pool.outputs + 1, used * sizeof(*requests));
    return used;
}

static void render_stage_lifetimes(size_t *last_read, const render_pass_t *pass)
{
    assert(last_read && pass && pass->stage_count <= RENDER_GAME_STAGES);
    const render_stage_t *stages = pass->stages;
    last_read[0] = 1;
    for (size_t i = 0; i < pass->stage_count; i++) {
        size_t step = i + 1;
        last_read[step] = step + 1;
        if (stages[i].input == RENDER_DISPLAY)
            last_read[0] = step;
        /* Step numbers increase, so each later reader extends the producer's lifetime. */
        size_t secondary = stages[i].secondary;
        assert(secondary < step);
        if (secondary)
            last_read[secondary] = step;
    }
}

static size_t render_find_stage_slot(const render_stage_pool_t *pool, render_request_t request,
                                     size_t step)
{
    assert(pool && pool->count < RENDER_EFFECT_SLOTS);
    assert(step && !request.floating);
    for (size_t i = 0; i < pool->count; i++) {
        render_request_t existing = pool->outputs[i];
        if (pool->last_read[i] < step && existing.width_px == request.width_px &&
            existing.height_px == request.height_px)
            return i;
    }
    return pool->count;
}
