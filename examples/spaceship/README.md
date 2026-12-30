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

## Browser flight chart

Build the optional chart with Emscripten and serve the output from localhost or HTTPS.

```sh
emcmake cmake -S . -B build-chart -DCMAKE_BUILD_TYPE=Release -DSPACESHIP_WEB_CHART=ON
cmake --build build-chart --target spaceship
python3 -m http.server 8000 --bind 127.0.0.1 --directory build-chart/examples/spaceship
```

Open [the WebGPU chart](http://127.0.0.1:8000/spaceship.html?render=chart-gpu)
or [the WebGL 2 chart](http://127.0.0.1:8000/spaceship.html?render=chart-gl).
The main camera stays on WebGL 2. The chart starts on WebGL 2 while WebGPU
initializes, and returns to it if the device is lost. The regular URL leaves the chart off.

The overhead view follows the displayed ship, with the negative Z axis pointing up.
The white arrow tracks heading. Amber marks the next gate, blue marks later gates
and green marks completed gates. The caption gives range and the vertical correction
to the next center in metres. The chart hides on a small canvas to avoid covering the controls.

Run the browser check with Python Playwright and WebGPU-capable Chrome.

```sh
python3 -B examples/spaceship/tests/chart.py build-chart/examples/spaceship --frames 180
```

The check compares the inset pixels, verifies the surrounding game survived the blit
and flies through the first checkpoint. It also forces device loss, WebGL restoration,
transfer failure and adapter refusal. Optional `--frames` reports game callback intervals
at launch. These include display pacing and cannot isolate GPU cost.
