# Rover

Follow the [build instructions](../../README.md#build-and-test), then launch the game from the repository root.

```sh
./build/examples/rover/rover
```

## Controls

| Input | Action |
| --- | --- |
| W A S D or arrows | Drive, or fly in free camera |
| Mouse | Look |
| Space | Tap for a short jump, hold for a high jump, or rise in free camera |
| Left Ctrl | Descend in free camera |
| C | Switch between chase camera and free flight, with a short audio cue |
| F1 | Draw colliders |
| F2 | Preview the next easing curve with a crosswind |
| F3 | Switch between nearest and filtered shadows |
| F4 | Toggle the impact pause, trigger gate and physics readout |
| R | Reset |
| Esc | Quit |

## Movement practice

Press **R** to face down the track. Hold **A** to drive left onto the low wooden
platform. Its 20 cm edge is below the 25 cm step limit. Keep going toward the orange
bank. The rover can follow gentle rises but loses traction on the steep face.
**F1** shows the platform's collider.

Look just beyond the platform for the yellow double-chevron sign. Press **C** to fly
around it and see the frame and striped post. The sign is a [Blender model](../../tests/assets/gltf/README.md)
loaded from `assets/meshes/marker.glb`. Its two nodes share four materials across seven
primitives. It is a visual marker with no collider.

Try tapping **Space**, then holding it through the top of a jump. Releasing early
cuts the climb. You can steer in the air, and the descent is faster than the climb.
At 60 Hz a jump still works for five steps after driving off the platform. Pressing
up to six steps before landing queues a jump for touchdown.

## Impact preview

Press **F4**, then jump with **Space** or drive straight into the crate with **W**.
The HUD changes from **IMPACT - READY** to **IMPACT - LAND** or **IMPACT - PROP**
when the rover approaches a contact at 2 m/s or faster. The game holds that pose for
four 60 Hz intervals, about 67 ms. Rendering and input continue. Press **F4** again
to disable the preview. Resetting clears a pending pause.

With **F4** on, press **F1** to see the trigger box halfway to the push crate.
Drive through it with **W**. **GATE** shows the last crossing, **BEGIN** on entry and
**END** on exit. The gate never blocks the rover. **NEAR** counts other bodies touching
a 3 m sphere around the rover, including the gate. **HIT** shows the first solid body slot
and its world normal (X, Y, Z) within 8 m straight ahead. Turn away to see **CLEAR**.

## Roof windsock

Hold **W** to inflate the striped windsock, then strafe with **A** or **D**. The mouth
turns first and the tip follows. Jump with **Space** to see it dip on the way up.
Release the keys to let it hang again, or press **R** to reset it immediately.

While parked, press **F2** to send a gust across the roof. The HUD names the curve
as the breeze builds and fades. Each press advances through the 11 curves, then
wraps to linear. The gust affects only the cloth.

[windsock.c](windsock.c) uses a smoothstep curve for lift, half-life damping for
airflow, inflation and heading, and springs for stretch, pitch and the trailing end.
It reads the rover's motion at each fixed step. Its three bands have no colliders.

## Shadow filtering

Park beside the crate and press **F3** to compare the edges of its shadow. The HUD
briefly shows the selected mode. Nearest is the default. Filtered blends four
samples to soften the edge.

## Browser

After a [web build](../../README.md#web-build), serve the generated files from the repository root.

```sh
python3 -m http.server 8765 --bind 127.0.0.1 --directory build-web/examples/rover
```

Open `http://localhost:8765/rover.html` and click the canvas to capture the mouse. Esc releases it. Reload the page to restart after quitting.

## Camera settings

Press **C** to switch views. When the title shows **settings persistent**, quit and
relaunch to return to the same camera mode. **R** restores chase mode and saves it
if the view changed. Position and orientation always start at the course spawn.

Rover writes `camera=chase` or `camera=free` in `settings.txt` under the per-user
directory for `nn3d/rover`. The browser title shows **settings session-only** because
reloading the page clears its files. If storage fails or the settings file is
malformed or from a newer version, Rover leaves it alone and uses session-only
settings. `--self-test` skips the user directory entirely.

## Course

The build copies `assets/` beside the executable. At startup, the rover loads [course.txt](assets/course.txt). Records can appear in any order. Blank
lines and `#` comments are allowed. The loader reports the file and physical line on error.

| Record | Fields |
| --- | --- |
| `player` | X, Z in metres, then rotation quaternion X Y Z W |
| `rock`, `crate`, `push-crate` | X, Z, positive scale, dynamic flag (0 or 1), then quaternion |
| `step` | X, Z, width and height in metres for a stationary square platform |
| `axis` | Action followed by `keys POSITIVE NEGATIVE`, `mouse-x` or `mouse-y` |
| `edge` | Action and physical key name, for example `edge jump space` |

A course needs one player, at least one prop, one axis and one edge. Quaternions are
normalized. Box props can turn in quarter turns that keep their faces axis-aligned.
The optional `push-crate` designates one dynamic crate for the scripted push test.
Pair `edge jump space` with `axis jump keys space none` to distinguish a tap from a hold.
Use lowercase key names from `nn3d/input.h`, dropping the `INPUT_KEY_` prefix.
See the shipped course for all action names. To change the default course, follow the [asset generation instructions](assets/README.md).

## Grayscale rendering

Run `rover --grayscale` to render the world in grayscale before drawing the HUD. Use `rover.html?grayscale=1` for the same effect in a browser.
To save a frame from the native self-test, run `./build/examples/rover/rover --self-test frame.ppm` from the repository root. Add `--grayscale` to capture a grayscale frame.

## Source

[game.c](game.c) implements the nn3d callbacks. [rover.c](rover.c) manages the window and advances the simulation at a fixed timestep. [demo.c](demo.c) sets up the scene, camera, and lighting. [selftest.c](selftest.c) runs the scripted driving checks for `--self-test`.

## Two-driver practice

Start the optional multiplayer mode from the repository root.

```sh
./build/examples/rover/rover --multiplayer
```

For WebGL, build with Emscripten and serve the web build over HTTP. Open
`examples/rover/rover.html?multiplayer=1`. Both builds run one fixed-tick room
and two clients in process. They use separate seeded loopback links with 40 ms
one-way delay and 10% packet loss. No external server is required.

- Wait for the steering guide to arrive. Drive with **WASD** or the arrows.
  Use the mouse to turn and **Tab** to take the other driver's seat. The
  unattended rover follows a circular course using the guide sent by the host.
- The rover with the mast is yours. Your client predicts its motion immediately
  and reconciles it with the server. The other rover plays back six ticks behind
  the estimated server time. **R** resets both. **C** switches to free flight.
- This mode uses planar driving projected onto the terrain. Props stay in place.
  Jumping, collision response and the **F4** impact preview belong to solo play.

The first HUD row shows the selected player, round-trip time from input receipts,
estimated input loss in percent and total bytes sent plus received in the last
second. The second shows prediction corrections per second, mean correction
distance in metres and the server's running count of repeated inputs.

The host sends a 312-byte guide of compressed steering vectors and rotations
on a dedicated reliable channel. Inputs and typed pose snapshots use a separate
route. The deterministic handshake cookies are for this isolated simulation only.

Run `ctest --test-dir build -R rover_multiplayer_test --output-on-failure` with
a display or an offscreen GL driver to exercise both views and draw the HUD.

## Prediction and rewind

Run `./build/examples/rover/rover --rewind` or open `rover.html?rewind=1` to watch a
repeating solo example. It scripts a short drive and adds a small prediction error.

- Rover saves the player at tick 40, restores that checkpoint and replays 12 steps for that
  player alone. The HUD counts the steps.
- A spring smooths the correction on a separate display graph. Watch the remaining error in
  centimetres fall to zero while the corrected simulation stays still.
- A downward probe through the checkpoint reports `HISTORY 40 HIT` alongside `LIVE 52 CLEAR`.
  The HUD uses the tick that the stored physics history actually sampled.

This scripted run repeats without input. Press Escape to quit. It uses the solo course
and does not load camera settings. Run it separately from `--multiplayer`. For a
one-frame check at the correction, run `rover --rewind --self-test`. To save that same
checked frame, append a PPM path, for example `rover --rewind --self-test replay.ppm`.
