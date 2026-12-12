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
| F6 | Compare chase motion with the rigid boom |
| R | Reset |
| Esc | Quit |

## Movement practice

Press **R** to face down the track. Hold **A** to drive left onto the low wooden
platform. Its 20 cm edge is below the 25 cm step limit. Keep going toward the orange
bank. The rover can follow gentle rises but loses traction on the steep face.
**F1** shows the platform's collider.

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

## Chase motion

In chase mode, press **F6** for a short shake. The HUD reads **CHASE - MOTION**.
Drive with **W** to widen the view, then strafe with **A** and **D** to see the
camera look ahead of the rover. Press **Space** to repeat the shake and watch the
camera smooth the jump. Press **F6** again for the original view. Motion starts
off each session and leaves the saved **C** camera choice alone. The F4 impact
preview takes priority in the HUD while enabled. The filtered shadow notice and
windsock gust labels also take priority while active. F6 has no effect in free flight.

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
