# nn3d

A C11 game engine and one example game. SDL3 is the platform. Rendering uses the calls shared by OpenGL 3.3 core and OpenGL ES 3.0, so the same code is meant to run on desktop and as WebGL 2. stb_image decodes files. Math, scene, physics, and terrain are in-tree. `examples/rover` is a game built on the engine the way an outside game would be.

## Commands

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
ctest --test-dir build --output-on-failure -LE gpu
./build/examples/rover/rover
./build/examples/rover/rover --self-test [frame.ppm]
./build/examples/rover/rover --grayscale
./build/examples/rover/rover --grayscale --self-test [frame.ppm]
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release && cmake --build build-web
python3 examples/rover/tools/gen_assets.py
```

The build uses `-Wall -Wextra -Werror -Wconversion -Wshadow`. stb_image is the one target compiled with warnings disabled, because upstream is not `-Wconversion` clean.

## Done

A change is done when the build is warning-free and `ctest` passes. Release builds compile asserts out under the same `-Werror`, so a helper or constant used only inside an `assert` fails the build; keep the checked value in a variable. `nn3d_core_test` is headless. The engine's `nn3d_gpu_test` and both rover window tests carry the `gpu` label. Use `-LE gpu` without a display. Linux CI runs the headless configuration, then full Release CTest under Xvfb with Mesa llvmpipe. [The test guide](tests/README.md) covers the browser run and golden regeneration. Show before and after images in a PR that changes a golden. A behaviour change in `src/core` comes with a check in `tests/`, since that is the only feedback loop that needs no screen.

## Workflow

All work goes through GitHub. Planned work is a GitHub issue, so find or open one (`gh issue list`) before starting rather than keeping a roadmap or to-do list in a file. A change lands as a pull request that references its issue (`Closes #N`), and `.github/workflows/ci.yml` runs on it.

## Boundaries

Each boundary exists so a specific later change stays cheap.

- `src/core` includes neither SDL nor OpenGL. The headless engine tests link only `nn3d_core`, and the web build must take core unchanged. `otool -L build/tests/nn3d_core_test` lists only the system library.
- `src/net` is the only code that includes socket headers or Emscripten's WebSocket API.
- `src/platform` is the only code that includes SDL, so an SDL upgrade touches one directory.
- `src/gfx` is the only code that includes OpenGL, and only through `src/gfx/gl.h`. Required rendering uses calls shared by GL 3.3 core and ES 3.0. Optional features may use an extension after checking support, and rendering must still work when it is unavailable. GLSL sources carry no `#version` line; `shader_build` prepends the dialect.
- The engine never includes or names anything under `examples/`. Tuning, key bindings, asset paths, colours, and scene layout belong to the game and reach the engine as configuration structs, so a second game can live in another repository. `grep -ril 'rover\|demo\|crate' src include` prints nothing.
- A game does not write a main loop. It defines the four functions in `include/nn3d/game.h` and links `nn3d_main`, because in a browser the page owns the loop and calls back once per frame.

## Frame

Right-handed, Y up. Local forward is -Z. Positive yaw is counter-clockwise from above. `forward (0,0,-1) × up (0,1,0) = right (1,0,0)`. The chase boom `(0, height, distance)` sits behind the follow node. Mouse right decreases yaw.

```c
vec3_t wish = control_wish_dir(forward, forward_axis, strafe);
/* +forward follows planar -Z at yaw 0. +strafe follows +X. */
```

## Scene and time

A parent index is lower than its child, so `scene_update` is one forward pass. Physics bodies are roots. A terrain node stays at the origin with scale 1, because physics samples the heightfield in world space. The game picks the fixed step through `timestep_t`; the rover steps at 60 Hz, runs at most 5 steps per frame, and clamps frame time to 0.25 s. A frame may run zero steps, so one-frame input that must reach the simulation is latched (`control_latch`) rather than read inside a step.

Keep an `nn_ref_t` for a node or body across frames or graph edits and resolve it before use.

The renderer interpolates between fixed-step poses. Use the ordinary setters inside a fixed step.
For frame-driven position or rotation, use the matching `scene_set_*_immediate` setter to update
both endpoints without disturbing other motion. A whole-scene reset takes a fresh snapshot.
Showing a hidden node starts its presentation at its current pose.

The engine clears one-frame input edges after each `game_frame`, because SDL delivers events before the frame runs.

## Dependencies

Small, permissively licensed C modules may be vendored under `third_party/`. Record the release, source and licence in that directory.

Use the newest release of each dependency that still builds under Emscripten. That is why the platform is SDL3 and not SDL2, and why SDL's GPU API is not used: it has no web backend.

## Style

C follows the write-legible-c standard: https://github.com/7etsuo/write-legible-c. The parts that differ most from common habit: every static function has a prototype with a contract comment above the first definition; one status enum per module with OK equal to 0; `MODULE_TRY` only in functions that acquire nothing; `_init`/`_deinit` for caller-owned storage and `_create`/`_destroy` for heap objects (a GPU handle is caller-owned, so `mesh_upload` pairs with `mesh_deinit`); no literals other than 0 and 1 outside named constants and data tables; 100 columns. Tests may state small expected values and indices inline where a name would only repeat the check's label.

Known style gap: the OBJ face parser in `src/core/mesh.c` still advances its token cursor in a loop condition.

## Assets

Models and textures made in Blender or taken from open-source libraries are welcome. For each one:
- Record the source address, author and licence in a README beside the file. Use only licences that allow redistribution in this repository (CC0 or an attribution licence whose terms are then followed). Read the licence on the asset's own page; do not assume it.
- Keep each file small (aim for under 1 MB) and prefer `.glb`. Do not add Git LFS.
- For a model authored in Blender, commit the `.blend` and the exact headless export command (`blender -b file.blend --python-expr ...` or a small script), so the `.glb` can be regenerated. CI never runs Blender.
- Engine test assets live under `tests/assets/`. Generated meshes stay for checks that need exact values; real models are the extra check that the importer survives real exporters.

`examples/rover/assets` is generated by `examples/rover/tools/gen_assets.py` and checked in. The generator is deterministic. Change the script, rerun it, and commit both. The build copies the assets beside the executable; the rover finds them through `host_base_path()`.

## Browser input

The Emscripten 7.0.2 build renders and takes keyboard input in desktop Chrome. To check mouse look, click the canvas in a normal tab, confirm that it holds pointer lock, then move the mouse and check that the view turns. An embedded preview may refuse capture.
