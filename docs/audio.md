# Moving sounds

Load a WAV with `audio_sound_create` and build a request with
`mixer_request(audio_sound_clip(sound))`. Set `positioned` and supply the source position,
velocity and distance limits. Set `loop` for a continuous sound. Update the listener with
`audio_set_listener` using the camera's world matrix and velocity in metres per second.

On the game thread, pass a `uint64_t` handle to `audio_play(&handle, &request)`. On success
you can call `audio_move(handle, position, velocity)` or `audio_stop(handle)` immediately.
The [audio API](../include/nn3d/audio.h) returns `AUDIO_ERR_VOICE` if the mixer rejected the
request or the voice has ended. Use `audio_play(NULL, &request)` for a one-shot you can
leave playing. Release the sound with `audio_sound_destroy` when done.
