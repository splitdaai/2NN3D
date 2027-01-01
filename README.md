# nn3d

nn3d is an agentic-first C11 engine for high-performance 3D multiplayer games. Developers
and coding agents can edit [game code and text data](CONTRIBUTING.md#how-games-are-made),
then build, replay and test games from the command line. [DogeOS sign-in](services/dogeos/README.md)
is optional.

Desktop and browser clients can share the same fixed-step simulation, physics and networking
code with a headless server. Clients use SDL3 for windowing and input. The renderer shares
shaders across desktop OpenGL and WebGL 2 for terrain, shadows, skyboxes and post-processing.

Start with [Spaceship](examples/spaceship/README.md), the primary desktop and browser
example. Fly through six gates and try the chase camera and crosswind controls.
[Rover](examples/rover/README.md) demonstrates terrain, ground vehicles, skinned animation,
materials and shadows. Contributors should demonstrate each new feature in at least one example.

[Build and test](#build-and-test) · [Web build](#web-build) ·
[Build a game](#building-a-game-on-nn3d) · [API guides](#api-guides)

## Multiplayer

nn3d supports real-time games where the server controls the shared world. When a player jumps,
the client can show the jump immediately while the server checks the move and sends the
result to nearby players.

- **Connections.** Native clients and servers can use UDP or WebSockets. Browser clients
  connect over WebSockets. Both transports use the same [network API](src/net/README.md).
- **Messages.** Use the [packet layer](include/nn3d/packet.h) to track acknowledgements and
  retry reliable messages. For frequent updates such as player positions, a newer update
  can replace one that was lost.
- **Client sessions.** A [client session](include/nn3d/client.h) handles connection setup,
  keepalives, acknowledgements, retries and the byte budget. Games read its status, new
  datagrams and completed reliable messages. The server's end of the reliable route uses
  the same [delivery API](include/nn3d/delivery.h).
- **World state.** Choose which entities and fields each player receives with the
  [replication API](include/nn3d/replica.h). The [snapshot codec](include/nn3d/snapshot.h)
  can send just the changes since the last snapshot that player acknowledged.
- **Local input.** Use [client prediction](include/nn3d/prediction.h) to simulate a command
  as soon as the player acts. When the prediction error exceeds your threshold, the client
  restores the server's state and replays pending commands.
- **Reconciliation.** [Player checkpoints](include/nn3d/control_replay.h) let a client replay
  one body and smooth the correction on a display graph. The server can query past collider
  poses in a bounded [physics history](include/nn3d/physics.h). See the
  [Rover example](examples/rover/README.md#prediction-and-rewind).

## Requirements

- CMake 3.16 or newer and a C11 compiler
- Python 3.7 or newer for native tests, including the headless run comparison checks
- SDL3 for native clients (`brew install sdl3` on macOS, `libsdl3-dev` or a source build on Linux)

The source tree includes [stb_image and cgltf](third_party/README.md).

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
The [test guide](tests/README.md) covers application checks, renderer checks and reference images.
Run `./build/examples/spaceship/spaceship` to fly or `./build/examples/rover/rover` to drive.

Headless CTest also [checks generated scenes, physics drops and quaternion properties](tests/README.md#seeded-properties-and-obj-fuzzing).
OBJ data can be loaded from a path or a byte span with `mesh_cpu_parse_obj_buffer`. Saved inputs
can be read from memory with `replay_load_buffer`. The native Clang OBJ fuzz target is opt-in.

### Keep only the image decoders a game uses

`NN3D_IMAGE_FORMATS` defaults to `ALL`. To build both examples with only the decoders
their assets use, run

```sh
cmake -S . -B build/small -DCMAKE_BUILD_TYPE=Release -DNN3D_BUILD_TESTS=OFF \
    '-DNN3D_IMAGE_FORMATS=BMP;PNG'
cmake --build build/small --target spaceship rover
```

Choose a semicolon-separated list of `BMP`, `GIF`, `HDR`, `JPEG`, `PNG`, `PNM` (PPM and PGM),
`PSD` and `TGA`, or `NONE` for a game using only raw or compiled pixels. Deflate support
for compiled meshes and textures stays available. Source images in asset packs, glTF
materials and height maps still need their decoders. Omitted formats fail at load time.

After adding the engine, call `nn3d_require_image_formats(my_game PNG JPEG)` in the game's
CMake file to catch missing formats at configuration time. Rover requires BMP and PNG.
The engine tests also need PNM and PNG, plus TGA for the native asset compiler test.

## Layout

| Path | Contents |
| --- | --- |
| [`cmake/`](cmake/) | Image format selection and asset staging |
| [`docs/`](docs/) | API guides, browser builds and replay comparisons |
| [`include/nn3d/`](include/nn3d/README.md) | Public headers, one per module |
| [`src/core/`](src/core/README.md) | Simulation, scene graph, physics, input, replay, OBJ and glTF loading, [asset packs](docs/asset-packs.md), [JSON worlds](docs/world-loader.md), packet handling, replication and prediction. |
| [`src/dogeos/`](src/dogeos/README.md) | Optional game sign-in event handling |
| `src/net/` | Native UDP and WebSocket transport, browser WebSocket client |
| [`src/platform/`](src/platform/README.md) | SDL3: window, host services, process entry point |
| [`src/gfx/`](src/gfx/README.md) | OpenGL: meshes, textures, shaders, skybox, renderer |
| [`services/dogeos/`](services/dogeos/README.md) | Optional DogeOS sign-in service that games can share |
| `examples/spaceship/` | Flight course and application checks |
| `examples/rover/` | Terrain course and application checks |
| `tests/` | Simulation and networking tests, GPU harness |
| `tools/` | Reusable asset build tools |
| [`third_party/`](third_party/README.md) | stb_image and cgltf |

Choose the CMake targets your game needs. For a smaller browser package, see the
[game and asset compilers](docs/compilation.md) and the
[Spaceship release profile](examples/spaceship/README.md#compact-web-release).

- `nn3d_core` provides the simulation, asset loaders, multiplayer protocol, and loopback simulator.
- `nn3d_dogeos` tracks [sign-in attempts](src/dogeos/README.md) reported by a game host.
  Try [Rover’s offline sign-in](examples/rover/README.md#offline-dogeos-sign-in).
- `nn3d_dogeos_web` connects an Emscripten game to the shared
  [wallet panel and desktop approval page](services/dogeos/web/README.md).
- `nn3d_dogeos_desktop` handles [native sign-in](src/dogeos/README.md#desktop-host)
  through that approval page. Enable it with `NN3D_DOGEOS_DESKTOP`.
- `nn3d_dogeos_match` and `nn3d_dogeos_gate` handle [verified match admission](src/dogeos/README.md#match-admission).
  Try [joining a match](examples/rover/README.md#join-a-match) on desktop or web.
- `nn3d_jobs` runs [independent batches and physics worlds](src/platform/README.md#independent-jobs)
  with optional native background workers. It also works in headless builds.
- `nn3d_net` adds network connections and links `nn3d_core`.
- `nn3d` adds windowing, audio, and rendering to `nn3d_core`.
- `nn3d_main` provides the client entry point and calls the game's four callbacks.

Conventions: right-handed, Y up, local forward is -Z, positive yaw is counter-clockwise seen from above. Simulation runs on a fixed step chosen by the game; rendering runs once per presented frame.

## Optional engine modules

| Name | CMake option | When disabled |
| --- | --- | --- |
| `gltf` | `NN3D_WITH_GLTF` | Omits cgltf, glTF import and GPU upload, and the world loader. |
| `instances` | `NN3D_WITH_INSTANCES` | Omits grass, crowds, instance draws and their shader sources. A nonempty instance or crowd pass returns `RENDER_ERR_ARG`. |

Both CMake options default to on. To disable either when embedding the engine,
turn off `NN3D_BUILD_TESTS` and `NN3D_BUILD_EXAMPLES` for the library build.
The full tests and examples require both modules.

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

A larger physics world adds trigger bits to each saved body. If a controller checkpoint
outgrows the default 256 bytes, set `NN3D_PREDICTION_STATE_BYTES` to fit it and rebuild
all consumers. This changes local history storage per tick and leaves wire commands unchanged.
See the [257-body example](tests/README.md#spatial-queries).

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

For a wheeled body, call [`control_vehicle_bind`](include/nn3d/control.h) after attaching
a dynamic root with `CONTROL_DRIVE_PHYSICS`. Pass action IDs and vehicle limits in
`control_vehicle_cfg_t`. Positive throttle drives forward, negative throttle reverses and
positive steer turns left going forward. Call `control_latch` each frame and `control_drive`
before each `physics_step`. Steering controls yaw, so use a separate node for mouse look.
Set `steer_positive_right` for a right-positive input map. `control.vehicle` contains the
steering angle and commanded distance. For wheel roll accumulate `control_vehicle_moved`
using the positions before and after physics and the final yaw, excluding resets.
For replay, record the command about to run (`control.vehicle.command`) as scripted axes,
including the parking brake as 0 or 1. Pass each playback tick through the same latch.
The local controller checkpoint includes steering, travel and pending input.

Games can configure adaptive rendering budgets with [`quality_cfg_t`](include/nn3d/quality.h).
Each game chooses the effects to limit at each tier.

For a chase camera, set the optional fields of `camera_cfg_t.motion` to lead a moving
target, smooth its vertical motion or widen the field of view at speed. Call
`camera_add_trauma` for a short, seeded shake. Set `motion_scale` to zero to disable
shake and lens changes while keeping the springs. A zeroed motion configuration
keeps the original rigid boom.

For a horizontal orbit, set `camera_cfg_t.chase.yaw_per_px` and pass horizontal
look pixels to `camera_add_yaw` before `camera_step_chase`. Positive input turns
the view right without turning the target. Set `recentre_rad_s` for a gradual
return behind a moving target at or above `recentre_min_mps`. A zero rate holds
the chosen angle.

For flight, call `camera_step_flight` on a free root camera before `scene_update`.
Pass the target's world position, Euler angles, speed and a toggle press edge.
Both arm presets follow pitch and yaw while keeping the horizon level. Set
`speed_s` to extend the arm at speed, `lead_m` to aim ahead and `floor_m` to
keep the eye above a minimum world height.

The engine includes built-in shaders. Use `shader_build` or `shader_build_files` to add your own.

For local iteration, [reload_files](include/nn3d/reload.h) stages a material, an OBJ and a
fullscreen fragment shader together between frames. Start with a zeroed `reload_t`. Keep
the old bindings if a load fails. After success, refresh all borrowed handles and update
any affected planar revision before drawing. Call `reload_deinit` before closing the GL
context. [Spaceship](examples/spaceship/README.md#preview-local-edits) shows the complete
flow without per-frame file checks.

`render_init` links the basic mesh, line and output programs. The first draw that needs
local lights, shadows, a sky, daylight or instancing links the corresponding programs.
To move that work into loading, call `render_prepare(&renderer, &pass)` with just the
desired feature settings. It reuses linked programs, including temporal antialiasing,
FXAA and supported bloom, without reading scene data or allocating render targets.

### Updating a scene

Use the [scene setters](include/nn3d/scene.h) with `scene_update_changed` to rebuild
only affected world matrices. It returns the number rebuilt. A parent change propagates
to descendants, and a clean frame returns zero immediately. The graph keeps a dense
parent-first index separate from material data, preserving node slots across edits.
After direct writes to node fields, call `scene_update` for a complete refresh.

`scene_interpolate_changed` builds a separate display graph, borrowing clean transforms
from the simulation and rebuilding interpolated poses and their descendants. The
[Spaceship view](examples/spaceship/view.c) updates its chase camera on this graph.

To place distant objects, keep absolute metres in double-precision `scene_point_t`
values. `scene_to_local` subtracts the origin before converting to a float vector.
`scene_to_absolute` converts back. Call `scene_rebase` between steps to move the origin,
shift all roots and previous positions together, and rebuild world matrices.
For a moving target, `scene_center_xz` returns its local coordinates and snaps the
horizontal origin to the nearest grid point when the target is more than a cell away
on either axis. It preserves the vertical origin.

Preserve absolute positions for distant objects that may lose precision in local floats. Keep
other systems such as lights and collision geometry in the same local frame. A fixed
heightfield expects its terrain node at the origin, so use a separate display graph
if simulation terrain cannot move.

## API guides

- [Compile assets and browser releases](docs/compilation.md) and [select a Lite build](docs/web_build.md).
- Load [asset packs](docs/asset-packs.md), [JSON worlds](docs/world-loader.md) and
  [glTF scenes and animations](docs/gltf.md).
- [Batch static geometry](docs/geometry.md#batching-static-geometry),
  [test occlusion](docs/geometry.md#occlusion) and [query spatial bounds](docs/geometry.md#spatial-queries).
- [Draw instanced ground cover](docs/instancing.md) and
  [stream visible meshes](docs/instancing.md#loading-visible-pages-in-the-background).
- [Light a view](docs/lighting.md#lighting-a-view), [adjust surfaces](docs/lighting.md#surface-and-image-controls)
  and [simulate time of day](docs/lighting.md#time-of-day).
- [Move sounds with game objects](docs/audio.md).
- [Record and replay input](docs/replay.md), [compare runs](docs/run-comparison.md) and
  [measure frame time](docs/profiling.md).

## Web build

The same sources build for the browser with Emscripten (`brew install emscripten` on macOS).

```
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web
ctest --test-dir build-web --output-on-failure
```

The build uses Emscripten's SDL3 port and targets WebGL 2. CTest runs the core tests under Node.

Games with separate asset packages can [select a Lite browser build](docs/web_build.md)
before downloading the runtime and textures.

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
