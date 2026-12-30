/* test_render_graph.c: verify display dependencies independently of the GPU. */

#include "../src/gfx/render_graph.h"
#include "test.h"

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
}
