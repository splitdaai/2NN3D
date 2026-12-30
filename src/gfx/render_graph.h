#ifndef NN_RENDER_GRAPH_H
#define NN_RENDER_GRAPH_H

#include "nn3d/render.h"

/* Compile the validated, private pass in place. Scratch must hold RENDER_GAME_STAGES
 * entries outside the borrowed list and remain live through presentation. Cannot fail. */
void render_graph_compile(render_pass_t *pass, render_stage_t *scratch);

#endif /* NN_RENDER_GRAPH_H */
