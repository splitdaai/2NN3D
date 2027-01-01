#ifndef NN_RENDER_GRAPH_H
#define NN_RENDER_GRAPH_H

#include "nn3d/render.h"

/* A plan names the required outputs without allocating or discarding any attachments. */
typedef struct {
    int32_t width_px;
    int32_t height_px;
    bool floating;
} render_request_t;

/* Compile the validated, private pass in place. Scratch must hold RENDER_GAME_STAGES
 * entries outside the borrowed list and remain live through presentation. Cannot fail. */
void render_graph_compile(render_pass_t *pass, render_stage_t *scratch);

/* Count the optional legacy final effect with the ordered display stages. */
size_t render_count_stages(const render_pass_t *pass);

/* Describe a scaled output, rounding each dimension up to at least one pixel. */
render_request_t render_plan_target(const render_pass_t *pass, uint32_t divisor,
                                    bool floating);

/* For a compiled pass with effects, fill one slot per intermediate draw and return
 * the request count after bloom. Allow RENDER_GAME_STAGES slots and up to that many
 * requests plus one for FXAA. Slot zero denotes the display target outside the pool. */
size_t render_collect_stages(size_t *slots, render_request_t *requests,
                             const render_pass_t *pass);

#endif /* NN_RENDER_GRAPH_H */
