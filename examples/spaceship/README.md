# Spaceship

Fly the six-gate course on desktop or in a browser. Hold W to cross the first gate,
then steer right and climb toward the second. Press R for a fresh start.

## Run from this checkout

Build from the repository root and launch the native flight example.

```sh
cmake -S . -B build
cmake --build build --target spaceship
./build/examples/spaceship/spaceship
```

For a local browser build, activate the Emscripten SDK first.

```sh
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web --target spaceship
python3 -m http.server 8000 --bind 127.0.0.1 --directory build-web/examples/spaceship
```

Open [Spaceship](http://127.0.0.1:8000/spaceship.html) and focus the canvas.

| Flight control | Keyboard or mouse | Xbox layout |
| --- | --- | --- |
| Accelerate or reverse | W or S | Right stick forward or back |
| Brake | S | Left trigger |
| Steer and pitch | A/D and Up/Down, or drag | Left stick |
| Rise and descend | Space or Q | Right or left bumper |
| Boost | Shift | A |
| Switch chase distance | C | X |
| Reset the flight and gates | R | B |
| Preview the next crosswind curve | F2 | |
| Switch between filtered and nearest shadows | F3 | |

The HUD and window title show speed and checkpoint progress. Fly through the six gates in
order. The tail follows airflow. Switching chase distance plays a short cue if an audio
device is available. Run `spaceship --grayscale` for the monochrome view.

Run `spaceship --gate-lights` to illuminate the course with 48 blue point lights, eight
around each checkpoint. Add `--self-test` to check the flight and report how many
candidate lights reached the exact sphere test on the last frame.

Try `spaceship --occlusion` to use the first hull triangle as an opaque occluder.
The renderer skips a colour draw only if that face hides the entire mesh bound.
The hull is small, so most views still submit every visible object.

Dragging turns the displayed hull and chase camera on the next frame, even between
simulation steps. The 120 Hz pilot applies the drag once on its next step.

Flight pauses while the window is unfocused or the tab is hidden. Press the controls
again after returning. If WebGL stops working, Spaceship waits for the browser to restore
graphics and resumes with the same speed and gate progress. Choose **Reload game** to
restart from the beginning if graphics do not return.

The [route, meshes, shader and camera cue](assets/README.md) ship beside the executable. The web build
packs them in `spaceship.data`. Serve it alongside the HTML, JavaScript and WebAssembly files.

The [flight view](view.c) keeps the pilot and route in absolute metres. Crossing
1,024 metres from the current horizontal origin on either axis recentres the view
on a nearby grid point. The ship, tail, gates and chase camera then draw in the
same local coordinate frame. During ordinary flight the camera update alone can
reuse every static gate transform.

## Compare launch trajectories

The headless planner uses the same flight controller and route. Each of nine steering
choices gets up to two seconds at 120 Hz to cross the first gate. The planner compares
their split times in input order. It requests two [background workers](../../src/platform/README.md#independent-jobs)
and also runs with serial dispatch. The playable game does not link the planner.

```sh
cmake --build build --target spaceship_trajectories
./build/examples/spaceship/spaceship_trajectories examples/spaceship/assets/route.txt
```

## Compact web release

From the project root, activate Emscripten and keep a native C compiler, CMake and
Python 3.9 or newer on the path. Give each profile its own build directory.

```sh
python3 -B tools/compile_game.py spaceship --build build-web/compact
python3 -m http.server 8000 --bind 127.0.0.1 --directory build-web/compact/web/examples/spaceship
```

The [release profile](release.json) keeps both meshes, the flight route, grayscale
shader, camera cue and shadows. It omits the unused glTF loader and instance
programs. The host compiler converts the hull and rail into compressed upload
buffers at the same virtual paths. Use the standard build above for editing OBJ
files or running the full test suite. Re-run the compiler after editing inputs.

`build-web/compact/sizes.json` lists each shipped file and the combined size when
each is served separately with gzip level 9. Serve the HTML, JS, Wasm and data
files together. The [compiler guide](../../tools/compilation.md) describes how to
set up another game and how to compile individual assets.

## Preview local edits

Run `./build/examples/spaceship/spaceship --preview` on desktop. While flying, edit the
copies of `hull.material`, `meshes/hull.obj` or `preview.frag` in
`build/examples/spaceship/assets/`. For example, replace the material's first row with
`1 0 0` to tint the hull red. Press F5 to reload all three for the next draw without
resetting the route or moving the camera. A bad edit keeps the previous set active.
Check the console, correct the file and press F5 again.

Copy any changes you want to keep back to the [source assets](assets/README.md#desktop-preview)
before rebuilding. The build refreshes the staged copies. The browser package omits the
developer material and effect.

## Optional rendering modes

The default uses a full-resolution scene with no temporal history. Select one mode
at launch. The HUD then shows the active mode and the scene's pixel dimensions.

| Native flag | Browser query | Behaviour |
| --- | --- | --- |
| `--adaptive` | `?render=adaptive` | Adjust scene resolution to the measured rendering load. |
| `--temporal` | `?render=temporal` | Accumulate subpixel samples at full resolution. |
| `--adaptive-temporal` | `?render=adaptive-temporal` | Enable both. |

Try [both modes locally](http://127.0.0.1:8000/spaceship.html?render=adaptive-temporal).
Press C or R to start a fresh view without blending the previous image.

The example budgets 6.94 ms for drawing, excluding the HUD and presentation. This
does not guarantee 144 Hz gameplay. At least 24 over-budget samples in a 32-sample
window lower the scale one step from 100% to 88% to 75%. After 24 settling samples,
120 consecutive samples under 70% of the budget raise it one step. The controller uses
CPU draw time and fresh GPU results where available. Reducing resolution can soften
detail. Keep these modes off for fixed-quality benchmarks. See the [renderer guide](../../src/gfx/README.md#scene-resolution-and-temporal-antialiasing)
for memory costs and limitations.

## Test Spaceship

Run the application checks from a native build with tests enabled. The windowed
checks use the same game entry point as interactive flight.

```sh
cmake --build build
ctest --test-dir build --output-on-failure -R '^spaceship_'
```

The [test guide](../../tests/README.md#spaceship-application-checks) covers these checks
and the browser test of the local WebAssembly build.

## Inspect a flight

Run the native release build twice from the repository root. Choose a fresh directory
for the two raw JSON records and final RGB captures. The comparison prints JSON to stdout.

```sh
python3 -B tools/compare_runs.py run --spec examples/spaceship/inspect.json \
  --binary build/examples/spaceship/spaceship --output-dir build/flight-report
```

The [fixture generator](tests/make_flight.py) records 180 ticks at 120 Hz. The pilot
boosts through the first gate, switches the chase camera, triggers a gust, then turns
and climbs. Each tick uses the game's flight controls, scene and instrument display.
The runner draws once per fixed step. This measures that playback workload, so use
an interactive run to judge input latency and display interpolation.

The [spec](inspect.json) sets per-tick limits on scene draws, triangles, binds,
streamed bytes and HUD work. See the [report guide](../../docs/run-comparison.md#inspect-a-replay)
for the timing breakdown and what the image check covers.

## Formation viewer

With the Emscripten configuration above, build the optional instance viewer and run
its standalone browser check. The check requires Python Playwright, Chrome, WebGPU
and `NN3D_BUILD_TESTS` enabled. The normal game remains on WebGL 2.

```sh
cmake --build build-web --target formation
python3 -B tests/gpu/web_instances.py build-web/examples/spaceship
python3 -m http.server 8000 --bind 127.0.0.1 --directory build-web/examples/spaceship
```

Open the [WebGL 2 viewer](http://127.0.0.1:8000/formation.html) or request
[WebGPU](http://127.0.0.1:8000/formation.html?webgpu). The page reports the active
backend. Pan the camera and toggle the orange leader to expose the ship directly
underneath. The viewer uses the same hull mesh, camera and instance data on both paths.

The browser check compares every RGBA pixel, including after a resize and with an empty
view. It reads back GPU-selected IDs in order and compares them to the CPU sphere test.
It also denies the adapter request to exercise the fallback. A different driver may
round edge pixels differently. Inspect any mismatch before judging performance.
