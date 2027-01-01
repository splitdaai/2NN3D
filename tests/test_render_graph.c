/* test_render_graph.c: verify display dependencies independently of the GPU. */

#include "../src/gfx/render_graph.h"
#include "test.h"

/* Verify the lifetime of a shared texture through its last composite. */
static void test_secondary_reuse(void);

void test_render_graph_run(void)
{
    const render_post_t effect = {.scene_sampler = 0, .stage_sampler = -1};
    const render_post_t composite = {.scene_sampler = 0, .stage_sampler = 1};
    const render_post_t generator = {.scene_sampler = -1, .stage_sampler = -1};
    const render_stage_t source[] = {
        {.program = &effect, .divisor = 3},
        {.program = &effect, .divisor = 2, .input = RENDER_DISPLAY},
        {.program = &composite, .divisor = 1, .input = RENDER_DISPLAY, .secondary = 2},
        {.program = &composite, .divisor = 1, .secondary = 2}
    };
    const render_pass_t config = {
        .stages = source, .stage_count = sizeof(source) / sizeof(source[0])
    };
    render_stage_t scratch[RENDER_GAME_STAGES] = {0};
    render_pass_t pass = config;
    render_graph_compile(&pass, scratch);
    test_check(pass.stage_count == 3 && pass.stages[0].divisor == 2 &&
               pass.stages[1].secondary == 1 && pass.stages[2].secondary == 1,
               "shared producer runs once, both consumers follow it after compaction");
    test_check(source[2].secondary == 2 && source[3].secondary == 2,
               "compiling a view leaves the borrowed declaration intact");
    pass = config;
    pass.post = &generator;
    render_graph_compile(&pass, scratch);
    test_check(pass.stage_count == 0 && pass.post == &generator,
               "standalone final effect has no upstream game work");

    const render_stage_t chain[] = {
        {.program = &effect, .divisor = 1},
        {.program = &generator, .divisor = 1},
        {.program = &effect, .divisor = 2}
    };
    pass = (render_pass_t){.stages = chain, .stage_count = sizeof(chain) / sizeof(*chain)};
    pass.post = &effect;
    render_graph_compile(&pass, scratch);
    test_check(pass.stage_count == 2 && pass.stages[0].program == &generator &&
               pass.stages[1].divisor == 2, "final effect keeps inputs back to the generator");
    test_secondary_reuse();
}

static void test_secondary_reuse(void)
{
    const render_post_t a = {.scene_sampler = 0, .stage_sampler = -1};
    const render_post_t b = {.scene_sampler = 0, .stage_sampler = -1};
    const render_post_t composite = {.scene_sampler = 0, .stage_sampler = 1};
    const render_stage_t stages[] = {
        {.program = &a, .divisor = 1},
        {.program = &b, .divisor = 1},
        {.program = &composite, .divisor = 1, .secondary = 1},
        {.program = &composite, .divisor = 1, .secondary = 1}
    };
    render_pass_t pass = {
        .width_px = 32, .height_px = 24, .stages = stages, .stage_count = 3,
        .post = &b, .reuse_stage_targets = true, .fxaa = false
    };
    size_t slots[RENDER_GAME_STAGES] = {0};
    render_stage_t scratch[RENDER_GAME_STAGES] = {0};
    render_request_t requests[RENDER_GAME_STAGES + 1] = {0};
    render_graph_compile(&pass, scratch);
    size_t used = render_collect_stages(slots, requests, &pass);
    test_check(used == 2 && slots[1] == 0 && slots[0] != slots[2] && slots[1] != slots[2],
               "B can reuse the display but the composite cannot overwrite either input");

    pass.stages = stages;
    pass.stage_count = 4;
    render_graph_compile(&pass, scratch);
    used = render_collect_stages(slots, requests, &pass);
    test_check(used == 2 && slots[3] != slots[0] && slots[3] != slots[2],
               "a second composite keeps A alive and can reuse B after its final read");
}
