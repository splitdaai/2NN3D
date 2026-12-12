/* game.c: the four hooks the engine's entry point calls to run the rover. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "convoy.h"
#include "nn3d/game.h"
#include "rollback.h"
#include "rover.h"
#include "selftest.h"

enum { GAME_FIRST_ARG = 1, GAME_LINK_STEPS = 600, GAME_SWITCH = GAME_LINK_STEPS / 2 };

static const char GAME_MULTIPLAYER_FLAG[] = "--multiplayer";
static const char GAME_REWIND_FLAG[] = "--rewind";
static const char GAME_MOTION_FLAG[] = "--camera-motion";
static const char GAME_GRAYSCALE_FLAG[] = "--grayscale";
static const char GAME_SELF_TEST_FLAG[] = "--self-test";

/* The command line: play, or run the scripted check and exit.
 * frame_path is the optional picture the check writes, or NULL. */
typedef struct {
    bool self_test;
    bool grayscale;
    bool multiplayer;
    bool rewind;
    bool motion;
    const char *frame_path;
} game_args_t;

struct game {
    rover_t rover;
    rollback_t *rollback;
    game_args_t args;
};

/* Parse the requested play mode, optional pass and self-test output. */
static game_args_t game_parse_args(int argc, char **argv);

/* Ignore unknown flags. Only a self-test accepts an optional output path. */
static void game_parse_option(game_args_t *args, const char *arg);

/* Runs the scripted check in place of a frame and maps its verdict to
 * GAME_DONE or GAME_ERR, so the program exits with the result. */
static game_status_t game_self_test(game_t *game, const char *frame_path);

/* Exercise both live views in place of the solo golden check. */
static game_status_t game_check_link(rover_t *rover);

game_status_t game_create(game_t **out_game, int argc, char **argv)
{
    if (out_game == NULL)
        return GAME_ERR;
    *out_game = NULL;

    game_args_t args = game_parse_args(argc, argv);
    if (args.rewind && args.multiplayer) {
        fprintf(stderr, "rover: choose either --rewind or --multiplayer\n");
        return GAME_ERR;
    }
    game_t *game = calloc(1, sizeof(*game));
    if (game == NULL)
        return GAME_ERR;
    /* Both scripted runs use the reference camera. The shared room supplies poses directly. */
    bool interactive = !args.self_test && !args.rewind;
    rover_options_t options = {
        .interactive = interactive,
        .camera_motion = args.motion && interactive && !args.multiplayer
    };
    if (rover_init(&game->rover, options) != ROVER_OK) {
        free(game);
        return GAME_ERR;
    }
    rover_status_t status = ROVER_OK;
    if (args.multiplayer)
        status = rover_enable_multiplayer(&game->rover);
    else if (args.rewind)
        status = rollback_create(&game->rollback, &game->rover);
    if (status == ROVER_OK && args.grayscale)
        status = rover_enable_grayscale(&game->rover);
    if (status != ROVER_OK) {
        game_destroy(game);
        return GAME_ERR;
    }
    game->args = args;
    *out_game = game;
    return GAME_OK;
}

input_t *game_input(game_t *game)
{
    if (game == NULL)
        return NULL;
    return &game->rover.input;
}

game_status_t game_frame(game_t *game)
{
    bool quit = false;

    if (game == NULL)
        return GAME_ERR;
    if (game->rollback) {
        const input_t *input = &game->rover.input;
        if (input_has_quit(input) || input_is_pressed(input, DEMO_ACTION_QUIT))
            return GAME_DONE;
        if (rollback_frame(game->rollback, game->args.self_test) != ROVER_OK)
            return GAME_ERR;
        if (game->args.self_test) {
            if (selftest_picture(&game->rover, game->args.frame_path) != SELFTEST_OK)
                return GAME_ERR;
            return GAME_DONE;
        }
        window_swap(game->rover.window);
        return GAME_OK;
    }
    if (game->args.self_test && game->args.multiplayer)
        return game_check_link(&game->rover);
    if (game->args.self_test)
        return game_self_test(game, game->args.frame_path);
    if (rover_frame(&game->rover, &quit) != ROVER_OK)
        return GAME_ERR;
    if (quit)
        return GAME_DONE;
    return GAME_OK;
}

void game_destroy(game_t *game)
{
    if (game == NULL)
        return;
    rollback_destroy(game->rollback);
    rover_deinit(&game->rover);
    free(game);
}

static game_args_t game_parse_args(int argc, char **argv)
{
    game_args_t args = { .self_test = false, .frame_path = NULL };

    if (argv == NULL)
        return args;
    for (int idx = GAME_FIRST_ARG; idx < argc; idx++) {
        if (argv[idx] != NULL)
            game_parse_option(&args, argv[idx]);
    }
    assert(!args.frame_path || args.self_test);
    return args;
}

static void game_parse_option(game_args_t *args, const char *arg)
{
    assert(args && arg);
    if (strcmp(arg, GAME_SELF_TEST_FLAG) == 0)
        args->self_test = true;
    else if (strcmp(arg, GAME_MULTIPLAYER_FLAG) == 0)
        args->multiplayer = true;
    else if (strcmp(arg, GAME_REWIND_FLAG) == 0)
        args->rewind = true;
    else if (strcmp(arg, GAME_MOTION_FLAG) == 0)
        args->motion = true;
    else if (strcmp(arg, GAME_GRAYSCALE_FLAG) == 0)
        args->grayscale = true;
    else if (args->self_test && args->frame_path == NULL && arg[0] != '-')
        args->frame_path = arg;
}

static game_status_t game_self_test(game_t *game, const char *frame_path)
{
    assert(game && game->args.self_test);
    assert(!game->rollback && !game->rover.convoy);
    selftest_status_t verdict = selftest_run(&game->rover, frame_path);

    if (verdict != SELFTEST_OK) {
        fprintf(stderr, "rover: self-test failed (status %d)\n", (int)verdict);
        return GAME_ERR;
    }
    printf("self-test ok\n");
    return GAME_DONE;
}

static game_status_t game_check_link(rover_t *rover)
{
    assert(rover && rover->convoy);
    for (size_t i = 0; i < GAME_LINK_STEPS; i++) {
        if (i == GAME_SWITCH) {
            input_feed_key(&rover->input, INPUT_KEY_TAB, true);
            convoy_latch(rover->convoy, &rover->input);
            input_feed_key(&rover->input, INPUT_KEY_TAB, false);
        }
        rover_status_t status = rover_tick(rover);
        if (status != ROVER_OK)
            return GAME_ERR;
    }
    if (!convoy_is_live(rover->convoy))
        return GAME_ERR;
    rover_status_t status = rover_draw(rover, false);
    return status == ROVER_OK ? GAME_DONE : GAME_ERR;
}
