/* render_graph.c: plan the reachable display effects before allocating GPU targets. */

#include <assert.h>

#include "render_graph.h"

/* Stage references are one-based. Slot zero means no secondary dependency. */
enum { RENDER_GRAPH_SLOTS = RENDER_GAME_STAGES + 1 };
_Static_assert(RENDER_GAME_STAGES <= UINT8_MAX, "Stage numbers must fit a secondary input");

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
