# nn3d

nn3d is a 3D multiplayer game engine written in C11. Desktop and browser clients can share
the same fixed-step simulation, physics, and networking code with a headless server.

Clients use SDL3 for windowing and input. The renderer shares shaders across desktop OpenGL and
WebGL 2, with support for terrain, shadows, skyboxes, and post-processing.

## Multiplayer

nn3d supports real-time games where the server controls the shared world. When a player jumps,
the client can show the jump immediately while the server checks the move and sends the
result to nearby players.

- **Connections.** Native clients and servers can use UDP or WebSockets. Browser clients
  connect over WebSockets. Both transports use the same [network API](src/net/README.md).
- **Messages.** Use the [packet layer](include/nn3d/packet.h) to track acknowledgements and
  retry reliable messages. For frequent updates such as player positions, a newer update
  can replace one that was lost.
- **World state.** Choose which entities and fields each player receives with the
  [replication API](include/nn3d/replica.h). The [snapshot codec](include/nn3d/snapshot.h)
  can send just the changes since the last snapshot that player acknowledged.
- **Local input.** Use [client prediction](include/nn3d/prediction.h) to simulate a command
  as soon as the player acts. When the prediction error exceeds your threshold, the client
  restores the server's state and replays pending commands.

## Requirements

- CMake 3.16 or newer and a C11 compiler
- SDL3 for native clients (`brew install sdl3` on macOS, `libsdl3-dev` or a source build on Linux)

stb_image is vendored in `third_party/`.

## Build and test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The headless build runs simulation and networking tests without SDL or OpenGL.

```sh
cmake -S . -B build-headless -DNN3D_HEADLESS=ON
cmake --build build-headless
ctest --test-dir build-headless --output-on-failure
```

The [loopback simulator](src/net/README.md#simulating-a-link) lets you reproduce packet loss,
delay, jitter, duplication, and reordering in headless tests.

To skip window tests in a full build, run `ctest --test-dir build -LE gpu`.
The [test guide](tests/README.md) covers the renderer checks and reference images. To try the engine, see the [Rover guide](examples/rover/README.md).

Headless CTest also [checks generated scenes, physics drops and quaternion properties](tests/README.md#seeded-properties-and-obj-fuzzing).
OBJ data can be loaded from a path or a byte span with `mesh_cpu_parse_obj_buffer`. Saved inputs
can be read from memory with `replay_load_buffer`. The native Clang OBJ fuzz target is opt-in.

## Layout

| Path | Contents |
| --- | --- |
| `include/nn3d/` | Public headers, one per module |
| `src/core/` | Simulation, scene graph, physics, input, replay, packet handling, replication, and prediction |
| `src/net/` | Native UDP and WebSocket transport, browser WebSocket client |
| `src/platform/` | SDL3: window, host services, process entry point |
| `src/gfx/` | OpenGL: meshes, textures, shaders, skybox, renderer |
| `tests/` | Simulation and networking tests, GPU harness |
| `third_party/` | stb_image |

Choose the CMake targets your game needs.

- `nn3d_core` provides the simulation, multiplayer protocol, and loopback simulator.
- `nn3d_net` adds network connections and links `nn3d_core`.
- `nn3d` adds windowing, audio, and rendering to `nn3d_core`.
- `nn3d_main` provides the client entry point and calls the game's four callbacks.

Conventions: right-handed, Y up, local forward is -Z, positive yaw is counter-clockwise seen from above. Simulation runs on a fixed step chosen by the game; rendering runs once per presented frame.

## Building a game on nn3d

In your game's `CMakeLists.txt`, use `FetchContent` to add nn3d and link a multiplayer client.

```cmake
include(FetchContent)
FetchContent_Declare(nn3d GIT_REPOSITORY https://github.com/StealthDobie/2NN3D.git GIT_TAG main)
FetchContent_MakeAvailable(nn3d)

add_executable(mygame game.c)
target_link_libraries(mygame PRIVATE nn3d_main nn3d nn3d_net)
```

For a headless server, provide your own `main` and link the server executable to `nn3d_net`.
Call `net_listen` to accept connections and `net_poll` to process events on the server thread.

When you include nn3d as a dependency, `NN3D_BUILD_EXAMPLES`, `NN3D_BUILD_TESTS`, and `NN3D_WERROR` default to `OFF`. Use `NN3D_SCENE_MAX_NODES` and `NN3D_PHYSICS_MAX_BODIES` to set the scene and physics capacities.

`nn3d_main` provides the entry point and calls `game_frame` once per frame on desktop and web. Define your game state and implement the four callbacks declared in [game.h](include/nn3d/game.h).

```c
#include "nn3d/game.h"

struct game { input_t input; /* window, scene, renderer, ... */ };

game_status_t game_create(game_t **out_game, int argc, char **argv); /* build everything */
input_t *game_input(game_t *game);          /* where the engine puts key and mouse events */
game_status_t game_frame(game_t *game);     /* one frame: step, draw, swap */
void game_destroy(game_t *game);            /* release everything */
```

Set input bindings with `input_map_t`, controller speeds with `control_cfg_t`, the camera lens and chase arm with `camera_cfg_t`, and the fixed step with `timestep_cfg_t`. To load assets beside the executable, use `host_base_path()` and `path_join`.

The engine includes built-in shaders. Use `shader_build` or `shader_build_files` to add your own.

## Recording and replaying input

Use [replay.h](include/nn3d/replay.h) to record the input consumed by fixed simulation steps. Call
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

The [headless replay test](tests/README.md#fixed-step-replay) shows a complete playback loop.

## Measuring frame time

A game can keep a caller-owned `perf_t` from [perf.h](include/nn3d/perf.h). Pick the history length
and hitch multiplier with `perf_init`. Use `host_ticks_ns()` at each boundary, or supply synthetic
timestamps in tests.

1. Call `perf_frame_begin` at the start of the frame. Pair `perf_scope_begin` and `perf_scope_end`
   around simulation, rendering and presentation. Repeated simulation intervals accumulate.
   Include `window_swap` inside `PERF_PRESENT` so vsync wait is measured separately. If the host
   paces callbacks, measure from the previous presentation and include the gap before the next
   callback in a second present interval. This keeps FPS tied to the actual frame cadence.
2. After `render_draw`, copy `renderer.stats`. It counts submitted draws, triangles, program binds
   and texture binds for that call, including shadow and fullscreen passes. HUD draws are separate.
   Set `pass.measure_gpu` to request timing. The renderer polls one outstanding query on a later
   timed draw and skips sampling while it is pending. Until a valid result arrives, GPU time is
   unavailable. WebGL also discards results after a disjoint event.
3. Commit the frame with `perf_frame_end`, passing the actual fixed-step count and draw statistics.
   On the next frame, call `perf_summarize` and `perf_build_overlay` with a reusable `hud_batch_t`.
   Draw a background with `render_draw_hud_rect`, then submit the text with `render_draw_hud_batch`.

The overlay reports frame time in milliseconds, FPS from the mean, fixed steps, CPU time excluding
present, the most recent GPU time, draw calls and triangles. The [GPU harness](tests/gpu/profile.c)
shows a working client. Measurements never feed back into the fixed-step simulation.

## Web build

The same sources build for the browser with Emscripten (`brew install emscripten` on macOS).

```
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web
ctest --test-dir build-web --output-on-failure
```

The build uses Emscripten's SDL3 port and targets WebGL 2. CTest runs the core tests under Node.

## Contributing

Start with the [open issues](https://github.com/StealthDobie/2NN3D/issues). The [contribution guide](CONTRIBUTING.md) explains how to test a change and submit it for review.

[AGENTS.md](AGENTS.md) describes the project's C style and module boundaries.

## References

- [Learn C Games Programming](https://learncgames.com/) by David Bolton: a reference for game programming in C with SDL.
- [write-legible-c](https://github.com/7etsuo/write-legible-c): the project's C style guide.
- [SDL3](https://wiki.libsdl.org/SDL3/FrontPage): window, input, timing, and the main-callback entry point.
- [stb_image](https://github.com/nothings/stb): image decoding. Its [licence notices](third_party/stb_image.h) offer a choice of MIT or public domain.

## Licence

nn3d is licensed under the [MIT License](LICENSE). Vendored third-party code retains its own licence notices.
