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

Run all ten application checks from a native build with tests enabled. The five
windowed checks use the same game entry point as interactive flight.

```sh
cmake --build build
ctest --test-dir build --output-on-failure -R '^spaceship_'
```

The [test guide](../../tests/README.md#spaceship-application-checks) covers these checks
and the browser test of the local WebAssembly build.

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
