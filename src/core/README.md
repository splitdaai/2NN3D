# Core engine

The headless half of the engine covers math, scene, physics, terrain, camera, controller,
input state, timestep, paths, OBJ parsing and glTF 2.0 import. It uses libm, stb_image
for image decoding and cgltf for parsing `.gltf` and `.glb` files.

The core tests run without a window. Nothing here includes SDL or OpenGL. Mesh and texture
handles are plain numbers here. `src/gfx` gives them meaning.

For a flying craft, give [`flight_cfg_t`](../../include/nn3d/flight.h) the action
ids, rates and starting pose. Each frame, pass `flight_read` to `flight_latch`, then call
`flight_step` once for every fixed step. A boost tap fires once even if its frame ran
no steps. Holding boost drives every step. The first step applies the accumulated look
angles and banking follows the look rate through the frame's remaining steps. Each step
reports the line it covered for course checks. Set `bounded` to rebound inside a
`physics_volume_t`. Copy `flight_t` to save a checkpoint.

To show look input between steps, keep a zeroed `flight_look_t` with the display state.
Before each positive step, replace it with `flight_snapshot_look` of the controller.
After scene interpolation, call `flight_present_look` on the displayed angles with the
same alpha. Use those angles for both the model and camera. Interpolation starts from
the preview when the step consumes the look, so the view stays continuous. Clear the
snapshot when snapping to a new pose.

For a course of checkpoints, read [gates](../../include/nn3d/gate.h) from text with
`gate_read_file`. Each line gives a center and the direction to fly through it:

```
gate 0 60 -200  0 0 -1   # straight ahead
gate 40 60 -260  1 0 0   # turn right
```

Pass each step's line to `gate_advance`. It passes gates in order, even when a fast craft
jumps over one between steps, and times each crossing within the step. Scores, markers and
best times stay in the game.

For wheeled motion, keep the movement root upright with yaw only. Its visual body
must be a direct child. Give both unit scale. Each wheel pivot is a direct child
of the body. Start the body and pivots with neutral axes and each axle pointing
along local X. Put mesh orientation corrections below these pivots because the rig
writes their positions and rotations.
Set hub offsets and limits in [`wheel_rig_t`](../../include/nn3d/wheel.h). For a smooth
takeoff, each radius minus its neutral hub Y should equal the root's resting height
above flat ground.

After physics each fixed step, pass the centre steering angle, signed total distance
and contact state to `wheel_rig_step`. It reads the current root pose directly and
fits to the same terrain triangles as physics. Set `airborne` while unsupported so
the visual body follows the root and wheels return to neutral travel. After restoring
the root and its own interpolation history, use `wheel_rig_reset` with the restored
motion to refit the body and wheels at both endpoints without changing other nodes.

A [windsock](../../include/nn3d/windsock.h) hangs from any moving node. Describe its bands
and response in `windsock_cfg_t`. Each fixed step, turn the mount's world velocity and the
wind into local airflow with `windsock_airflow` and pass it to `windsock_step`. Then place
one child of the mount per band from `windsock_pose`. The game draws the bands and chooses
when to start a gust. The cloth never changes the motion of its mount.
