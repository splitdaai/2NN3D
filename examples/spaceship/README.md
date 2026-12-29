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

The [route, meshes, shader and camera cue](assets/README.md) ship beside the executable. The web build
packs them in `spaceship.data`. Serve it alongside the HTML, JavaScript and WebAssembly files.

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

Run all eleven application checks from a native build with tests enabled. The six
windowed checks use the same game entry point as interactive flight.

```sh
cmake --build build
ctest --test-dir build --output-on-failure -R '^spaceship_'
```

The [test guide](../../tests/README.md#spaceship-application-checks) covers these checks
and the browser test of the local WebAssembly build.
