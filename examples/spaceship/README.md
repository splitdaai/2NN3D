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

## Test Spaceship

Run all eleven application checks from a native build with tests enabled. The six
windowed checks use the same game entry point as interactive flight.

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
