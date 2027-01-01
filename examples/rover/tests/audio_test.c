/* Uses the example's generated cue and native SDL target. The core suite is SDL-free. */

#include <stdio.h>
#include <stdlib.h>

#include "nn3d/audio.h"

/* argc/argv and int result are required by the hosted C entry point. */
int main(int argc, char **argv)
{
    enum { AUDIO_TEST_ARGS = 2 };
    if (argc != AUDIO_TEST_ARGS) {
        fprintf(stderr, "expected path to test WAV\n");
        return EXIT_FAILURE;
    }
    audio_sound_t *sound = NULL;
    audio_status_t loaded = audio_sound_create(&sound, argv[1]);
    if (loaded != AUDIO_OK) {
        fprintf(stderr, "could not load %s (%d)\n", argv[1], (int)loaded);
        return EXIT_FAILURE;
    }
    audio_status_t first = audio_sound_play(sound);
    audio_status_t replay = audio_sound_play(sound);
    audio_sound_destroy(sound);
    if (first != AUDIO_OK || replay != AUDIO_OK) {
        fprintf(stderr, "initial playback %d, replay %d\n", (int)first, (int)replay);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
