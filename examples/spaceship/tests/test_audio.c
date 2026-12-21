/* Exercise the actual camera-switch cue on the native SDL dummy device. */

#include <stdio.h>
#include <stdlib.h>

#include "nn3d/audio.h"

/* Reject a silent or missing mono cue before queueing it. */
static bool cue_has_signal(mixer_clip_t clip);

/* argc/argv and int result are required by the hosted C entry point. */
int main(int argc, char **argv)
{
    enum { AUDIO_TEST_ARGS = 2, EXPECTED_PLAYS = 2 };
    if (argc != AUDIO_TEST_ARGS) {
        fputs("expected path to the Spaceship camera cue\n", stderr);
        return EXIT_FAILURE;
    }
    audio_sound_t *sound = NULL;
    audio_status_t loaded = audio_sound_create(&sound, argv[1]);
    if (loaded != AUDIO_OK) {
        fprintf(stderr, "could not load %s (%d)\n", argv[1], (int)loaded);
        return EXIT_FAILURE;
    }
    if (!cue_has_signal(audio_sound_clip(sound))) {
        audio_sound_destroy(sound);
        fputs("expected a non-silent mono camera cue\n", stderr);
        return EXIT_FAILURE;
    }
    audio_status_t first = audio_sound_play(sound);
    audio_status_t replay = audio_sound_play(sound);
    audio_stats_t stats = {0};
    audio_status_t sampled = audio_get_stats(&stats);
    audio_sound_destroy(sound);
    /* A callback may have admitted either or both voices before the snapshot. */
    if (first != AUDIO_OK || replay != AUDIO_OK || sampled != AUDIO_OK ||
        stats.rejected || stats.started + stats.pending != EXPECTED_PLAYS) {
        fprintf(stderr, "camera cue playback %d, replay %d, stats %d\n",
                (int)first, (int)replay, (int)sampled);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

static bool cue_has_signal(mixer_clip_t clip)
{
    if (clip.stereo || !clip.samples)
        return false;
    for (size_t i = 0; i < clip.frames; ++i) {
        if (clip.samples[i] != 0)
            return true;
    }
    return false;
}
