#ifndef NN_RUNNER_INTERNAL_H
#define NN_RUNNER_INTERNAL_H

#include "nn3d/runner.h"

/* Consume engine options, preserving argv[0], the game options and the trailing NULL. */
runner_status_t runner_parse(int *argc, char **argv);

/* Advance one SDL iteration. Return GAME_DONE after writing the complete record. */
game_status_t runner_frame(game_t *game);

/* Release any partial run before destroying the game. */
void runner_deinit(void);

#endif /* NN_RUNNER_INTERNAL_H */
