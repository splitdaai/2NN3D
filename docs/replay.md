# Recording and replaying input

Use [replay.h](../include/nn3d/replay.h) to record the input consumed by fixed simulation steps. Call
`replay_init` with caller-owned step storage, the fixed step in seconds, and the number of action
IDs. The recording and playback games must agree on the action order and initial scene.

- On each input frame, call `replay_latch` before `input_end_frame`. Presses survive frames with
  zero steps. The first successful `replay_record` consumes them once.
- At each fixed step, pass `replay_record` the device input and the absolute yaw and pitch the
  simulation uses, in radians. With the built-in controller, `control_look_capture` copies the
  angles it applies into a caller-owned vector and leaves it alone on frames without look input.
  Initialize the vector to the authored angles and keep it across frames. Reconstructing angles
  from the quaternion can change their bits. The replay stores pitch (X) and yaw (Y). Games
  that also vary roll must reproduce it separately.
- For playback, call `replay_apply` with the tick index and a simulation `input_t`. Apply its
  returned angles using the same pose setters as the live game, update the scene, then latch the
  scripted actions and drive physics. Skip frame-driven mouse look during playback. A recording
  game can use a separate simulation input to run the freshly recorded tick through this same path.
- `replay_save` and `replay_load` use a versioned file. Headers with a different step length or
  action count are rejected.
- `replay_hash` covers every live node, including a frame-driven chase camera. In a mixed scene,
  use `replay_hash_nodes` with references to the nodes whose local transforms affect gameplay.
  Include their gameplay ancestors. All live bodies still contribute pose, velocity, and ground
  flags. Passing `NULL, 0` hashes just those body fields.

For measured native runs, [compare two replays](run-comparison.md) using a JSON spec.

The [headless replay test](../tests/README.md#fixed-step-replay) shows a complete playback loop.
