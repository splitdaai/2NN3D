# nn3d

nn3d is a 3D multiplayer game engine written in C11. Desktop and browser clients can share
the same fixed-step simulation, physics, and networking code with a headless server.

Clients use SDL3 for windowing and input. The renderer shares shaders across desktop OpenGL and
WebGL 2, with support for terrain, shadows, skyboxes, and post-processing.

Start with [Spaceship](examples/spaceship/README.md), the primary desktop and browser
example. Fly through six gates and try the chase camera and crosswind controls.
[Rover](examples/rover/README.md) demonstrates terrain, ground vehicles, skinned animation,
materials and shadows. Contributors should demonstrate each new feature in at least one example.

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
For renderer timing and image comparisons, start with the [Cybertruck drive on Copper Wash](tests/benchmark/README.md).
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
| `include/nn3d/` | Public headers, one per module |
| `src/core/` | Simulation, scene graph, physics, input, replay, OBJ and glTF loading, [asset packs](#loading-an-asset-pack), [JSON worlds](docs/world-loader.md), packet handling, replication and prediction. |
| [`src/dogeos/`](src/dogeos/README.md) | Optional game sign-in event handling |
| `src/net/` | Native UDP and WebSocket transport, browser WebSocket client |
| `src/platform/` | SDL3: window, host services, process entry point |
| `src/gfx/` | OpenGL: meshes, textures, shaders, skybox, renderer |
| [`services/dogeos/`](services/dogeos/README.md) | Optional DogeOS sign-in service that games can share |
| `examples/spaceship/` | Flight course and application checks |
| `examples/rover/` | Terrain course and application checks |
| `tests/` | Simulation and networking tests, GPU harness |
| `tools/` | Reusable asset build tools |
| `third_party/` | stb_image and cgltf |

Choose the CMake targets your game needs. For a smaller browser package, see the
[game and asset compilers](tools/compilation.md) and the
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

### Preparing shaders and reloading assets

`render_init` links the basic mesh, line and output programs. The first draw that needs
local lights, shadows, a sky, daylight or instancing links the corresponding programs.
To move that work into loading, call `render_prepare(&renderer, &pass)` with just the
desired feature settings. It reuses linked programs, including temporal antialiasing,
FXAA and supported bloom, without reading scene data or allocating render targets.

For local iteration, [reload_files](include/nn3d/reload.h) stages a material, an OBJ and a
fullscreen fragment shader together between frames. Start with a zeroed `reload_t`. Keep
the old bindings if a load fails. After success, refresh all borrowed handles and update
any affected planar revision before drawing. Call `reload_deinit` before closing the GL
context. [Spaceship](examples/spaceship/README.md#preview-local-edits) shows the complete
flow without per-frame file checks.

## Moving sounds

Load a WAV with `audio_sound_create` and build a request with
`mixer_request(audio_sound_clip(sound))`. Set `positioned` and supply the source position,
velocity and distance limits. Set `loop` for a continuous sound. Update the listener with
`audio_set_listener` using the camera's world matrix and velocity in metres per second.

On the game thread, pass a `uint64_t` handle to `audio_play(&handle, &request)`. On success
you can call `audio_move(handle, position, velocity)` or `audio_stop(handle)` immediately.
The [audio API](include/nn3d/audio.h) returns `AUDIO_ERR_VOICE` if the mixer rejected the
request or the voice has ended. Use `audio_play(NULL, &request)` for a one-shot you can
leave playing. Release the sound with `audio_sound_destroy` when done.

## Batching static geometry

Use [mesh_batch_next](include/nn3d/mesh_batch.h) at load time to combine rigid
parts that always move, draw and cast shadows together. Supply the CPU meshes in
draw order, each with a batch-local transform, texture and shared material pointer.
Each call consumes the first run with the same material pointer and texture ID.
Exact vertex matches share an index. UV seams, hard edges and tangent signs survive.

Start with a zeroed `mesh_cpu_t`, then call `mesh_batch_next(&cpu, &used, parts, count)`.
On success, upload `cpu` with `mesh_upload`, release it with `mesh_cpu_deinit` and use
the first part's material and texture on the node. Repeat at `parts + used` with
`count - used` remaining. The [flight course](examples/spaceship/course.c) uploads
one eight-rail ring and places that mesh at each checkpoint.

Keep separate batches for different visibility, detail or local-light selections.
Each resulting mesh has one bound, so a larger batch can trade fewer draws for
more submitted triangles. Blended and individually animated geometry should stay
on separate nodes to preserve sorting and motion.

## Loading a glTF scene

For Meshopt or Draco geometry, [convert the model to a GLB](tools/gltf/README.md)
before packaging. The native and browser loaders share the same decoded file.

[gltf.h](include/nn3d/gltf.h) imports glTF 2.0 triangle meshes with opaque
metallic-roughness materials and optional PNG or JPEG textures. Use `gltf_asset_create`
for a local `.gltf` or `.glb` and its relative files. Use `gltf_asset_create_memory`
for self-contained bytes.
Both paths work headlessly. Inspect primitives with `gltf_asset_mesh` and RGBA pixels with
`gltf_asset_image`. For rendering, include [gltf_gpu.h](include/nn3d/gltf_gpu.h).

1. With a graphics context current, call `gltf_gpu_create` once per asset. Skip this step
   for a headless scene.
2. Pass the asset to `gltf_scene_add` with a `gltf_placement_t` containing a parent index
   (or `NN_NONE`) and the upload (or `NULL`). Each instance borrows the same GPU resources.
   The loader places the default scene, falling back to the first scene or all parentless
   nodes if the file has no scenes. Multiple primitives share the first primitive's transform.
3. Call `scene_update` before reading world transforms. Both systems use +Y up.
   The [glTF front](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#coordinate-system-and-units)
   faces +Z. Rotate the parent half a turn around Y to face the engine's -Z forward.
4. Once the instances are gone, call `gltf_gpu_destroy` with the context current, then
   `gltf_asset_destroy`.

To control a named part, supply a separate `gltf_instance_t` through `placement.instance`
for each placement. After `gltf_scene_add`, call `gltf_instance_find(&instance, &ref, "hinge")`.
Keep the asset and scene alive for lookups. The first matching transform in breadth-first
order wins. Check for `GLTF_OK` and use `scene_resolve_ref` before editing the node.

`GLTF_ERR_CAPACITY` leaves the graph untouched and reports the number of slots required.
Only free slots above the parent are eligible. The loader keeps supplied tangents and
generates missing ones from UVs, accounting for the top-first image origin. Read
the frame from each vertex's `tangent` field. Each `gltf_mesh_t.maps` entry records an
image index and its colour space. Maps require untransformed `TEXCOORD_0`.
Base colour and emission use sRGB. Normal maps and packed roughness (green) and metallic
(blue) use linear data. Each image uploads once per encoding, even when several materials
share it. The glTF defaults for both roughness and metallic are one. Sparse accessors,
compressed geometry and KTX2 are unsupported.

For static level geometry, [load a JSON world](docs/world-loader.md) to place glTF models
through your game's asset resolver.

### Blending glTF morph targets

Load one unskinned triangle primitive with one mesh node and up to eight dense targets.
Each target can supply float VEC3 offsets for position, normal or tangent on an existing
attribute. Missing weights start at zero. Node weights override mesh weights. The ordinary
mesh and static upload already include this default pose.

1. Read `morph_targets` and `morph_clips` from `gltf_asset_info`. A clip contains one STEP or
   LINEAR channel of scalar float weights. Mixed skin and weight animation is unsupported.
2. Call `gltf_morph_sample` with a clip index, time in seconds and loop flag. Sample a second
   clip on its own clock and use `gltf_morph_blend` to crossfade from zero to one. To fade
   back to the default pose, sample clip `NN_NONE`.
3. For CPU work, supply separate scratch vertices to `gltf_morph_deform`. Reuse primitive
   zero's index buffer. Each deformation starts from the authored base, expands deltas to
   match flat-shaded corners and rebuilds missing normals or tangents.
4. For rendering, call `gltf_gpu_morph` once per changed pose before drawing. It updates the
   shared vertex buffer. Use one upload per independently animated object. Pass the returned
   mesh to `scene_set_drawable` on each placement to update the bounds. Disable shadow caching
   or advance its revision whenever the shape changes.

The [Spaceship wings](examples/spaceship/wings.c) blend two looping clips as speed changes.

### Animating a skin

For skeletal animation the importer supports one skin and one mesh. Its primitives share
a palette. The selected scene uses one leaf mesh node and TRS joint or transform nodes.
Use four influences per vertex and STEP or LINEAR translation, rotation and scale channels.
Rotation keys can use floats or normalized signed or unsigned bytes or shorts.
The loader normalizes weights and reorders the skeleton, inverse binds, key targets and
influences together. The scene graph holds the object. The skeleton holds its joints.

1. Borrow the skeleton and a clip with `gltf_asset_skeleton` and `gltf_asset_clip`.
   Keep the asset alive. For authored data use `anim_skeleton_init` and `anim_clip_init`.
   Keep the parent-first joint, channel and key arrays alive until the last sample.
   Upload custom geometry with `mesh_upload_skin` and four weights per vertex.
2. Set `skin_nodes` and `skin_capacity` on the placement to receive one node reference
   per primitive. Reserve one local transform per joint for each pose.
3. Sample the initial pose with `anim_sample`. At each fixed step save the current pose as
   the previous pose, then call `anim_step`. Passing an `anim_motion_t` extracts joint zero's
   XZ displacement and yaw to apply once to the body, including any full loops.
   Pass NULL to keep them in the pose.
4. For a crossfade, save the displayed pose with `anim_transition_begin` and call
   `anim_transition_step` towards the live target at fixed steps. Restart from the
   currently displayed pose to interrupt a transition.
5. As in [the animated flag](examples/rover/pennant.c), blend the fixed poses with
   `anim_blend` and the frame alpha. Call `anim_build_palette` once and supply one
   `render_skin_t` per primitive to the render pass. Both color and shadow passes use
   these matrices. Omitting the palette draws the original geometry.

The renderer reserves 16 vertex uniform vectors for the model, MVP, shadow and normal
matrices and the skin enable flag. Each joint uses four more vectors. On a minimum OpenGL ES 3.0 budget of 256
vectors this leaves 60 joints. Check `renderer.max_skin_joints` at runtime. A ceiling of 128
limits the shader's uniform array on higher-capacity hardware. Larger submissions return
`RENDER_ERR_LIMIT`. The culling sphere expands by the current palette's largest stretch
and displacement, accounting for nonuniform scale and shear.

For a [custom material](src/gfx/README.md#ggx-materials), start with
`scene_material_default()` for a rough non-metal.

### Animated crowds

Use [crowd.h](include/nn3d/crowd.h) for many copies of one opaque skinned mesh
playing the same loop at different phases. The [Rover flags](examples/rover/pennant.c)
show the upload and playback lifecycle.

1. Call `anim_bake_loop(clip, samples, out)` once for a positive-duration clip with
   the mesh's joint order. Supply one local pose and one model matrix per joint as
   scratch space. The engine writes `samples * clip->skeleton.count` skin matrices
   to `out.skin` at even intervals, excluding the repeated endpoint. Pass this array
   and its matrix count to `crowd_create` on a null handle with the graphics context current.
   The RGBA32F texture uses four texels per joint and one row per sample, or 64 bytes
   per joint per frame. Both dimensions must fit the device texture limit.
   The CPU array can be released immediately.
2. Call `crowd_set_actors` with position, yaw, positive uniform scale, linear tint and
   phase in frames. Update this buffer only when placements or offsets change.
   Pass zero actors to hide the group.
3. Call `crowd_seek` with the fractional frame, for example elapsed seconds times the
   sample rate. Add the group to `render_pass_t.crowds` and set `crowd_count`.
   The vertex shader interpolates between neighbouring samples including the loop
   seam. Each visible group costs one instanced draw per view. The caller chooses
   which groups to submit. Mirrors track playback and placement changes automatically.
   Advance the mirror revision after editing borrowed textures or recycling GPU names.
4. Call `crowd_destroy` before releasing the mesh, opaque sRGB albedo or graphics context.

Crowds use instance lighting, fog and shadow receiving. Keep individual skins for
shadow casters, local lights, material maps, per-actor culling or exact joint rotations.
Linear interpolation of matrices can shorten limbs across large angular steps.
Use closely spaced samples and compare the poses against the original clip.

## Loading an asset pack

[asset_pack.h](include/nn3d/asset_pack.h) reads a bounded pack from a native or virtual
filesystem path. `asset_pack_create` validates the index and keeps the file open.
Use `asset_pack_size` to size a buffer, then `asset_pack_read` to read just the named
entry. Call `asset_pack_destroy` to close the file. Keep the file unchanged while it
is open and serialize reads through the same handle.

For loader diagnostics, pass `&pack`, `&error` and the path to
`asset_pack_create_detailed`. On failure, `asset_pack_error_t` identifies the field
and the one-based record number. For example, a duplicate second key reports record
2 and field `key`. Record zero means a file-level problem such as an invalid count.
Success clears both fields.

With a graphics context current, pass an encoded image to
[`texture_load_2d_memory`](include/nn3d/texture.h). After the upload returns, the game
can release its encoded bytes. Release the GPU texture with `texture_deinit`.

`NN3DPK01` starts with that eight-byte magic, followed by a little-endian 32-bit entry
count from 1 to 256. Each 72-byte index record contains a 64-byte key field, a
little-endian 32-bit absolute file offset and a little-endian 32-bit payload length.
Keys contain 1 to 63 ASCII bytes in the range `!` through `~`, followed by a zero
terminator and zero padding. Keys are case-sensitive lookup names sorted in strictly
increasing byte order. Payloads immediately follow the index in record order, with
no gaps or trailing bytes. Payloads must be 1 byte to 16 MiB and the entire file is
limited to 64 MiB. The pack preserves payload bytes, so games can store compressed images
such as PNGs.

Import `write_pack` from [`tools/asset_pack.py`](tools/asset_pack.py) in a Python build
script. Pass a `pathlib.Path` and a mapping from keys to encoded bytes. Add nn3d's
`tools/` directory to the script's Python module search path. See
[Rover's generator](examples/rover/tools/gen_assets.py) for a caller and the
[platform guide](src/platform/README.md#shipped-asset-packs) for packaging.

## Spatial queries and occlusion

Use [spatial.h](include/nn3d/spatial.h) for candidate queries over world-space boxes.
Supply `SPATIAL_BOXES_PER_SLOT * count` boxes to `spatial_init`. Put nearby objects
in adjacent slots where practical. Call `spatial_set` after moving each object or
pass `NULL` to remove it. Use `spatial_bounds` with matching endpoints and half
extents for a mesh, or the light radius on each axis for a point light. For a ray
segment, supply both endpoints and zero half extents. A failed update or bounds
calculation requires a direct scan until the index is valid again.

```c
for (size_t i = spatial_next(&index, query, 0); i != NN_NONE;
     i = spatial_next(&index, query, i + 1)) {
    /* Apply exact tests to slot i. Touching bounds are included. */
}
```

`physics_step` uses this index for 16 through 256 body slots. The solid solver
refits moved bodies before visiting the next pair in slot order. Dense passes
fall back to direct scans. `world.report.pair_tests` counts actual solid pair
tests. The scratch array uses 48 bytes per configured slot, capped at 12 KiB.
Trigger events and isolated player replay still use their original scans.

For a large opaque surface, call [draw_capture_occluder](include/nn3d/draw_queue.h)
after uploading its mesh. Pass the same CPU mesh and a zero-based triangle index.
The function copies that face so you can release the CPU arrays. Set its `node`
with `scene_capture_ref` after placement and pass the face to `render_pass_t.occluder`.
Capture it again if you replace the mesh. The main view skips a rigid colour
draw only when its entire bound projects inside and behind that face. A clipped
face disables the test. Shadow casters and main-view detail requests stay intact.
Reflected views skip the occlusion test. A fully hidden mirror can skip capture
and its own detail requests. Leave the pointer null to avoid the extra CPU work. See
[Spaceship](examples/spaceship/README.md) for the opt-in hull example.

## Instanced ground cover

Use [scatter_generate](include/nn3d/scatter.h) to fill caller-owned instance and cell arrays.
Set a seed, target density, minimum gap and scale range. Restrict placement by terrain height,
the Y component of its normal and optional exclusion circles. Each cell bounds a contiguous
range of samples, so adjacent visible cells can share one draw.

Supply those arrays, the uploaded mesh, texture and material in a `render_batch_t`. Set
`pass.batches` and `pass.batch_count` for each draw. The renderer borrows the arrays, culls
cells and shrinks instances near `max_distance_m`. Set the distance to zero to disable that limit.

For stable batches, keep one zeroed `render_resident_t` per mesh and call
`render_resident_init(&storage, &batch)` with the original CPU data. On success set
`batch.resident = &storage` and `batch.instances = NULL`. You may release the CPU records.
Keep the cell array, count and mesh live. On failure the batch can still stream.
Use `render_resident_update(&storage, first, items, count)` between draws for contiguous
edits. Maintain conservative cell bounds and advance the planar revision after edits.
Call `render_resident_deinit(&storage)` before freeing the mesh with its context current.

When the CPU mesh is available at setup, use
`render_resident_init_mesh(&storage, &cpu, items, count)` to let the resident own
both uploads. Use `storage.mesh` as the batch mesh and release only the resident.
The opaque white WebGL pass can reuse coincident positions on small repeated
meshes when all three normals of each triangle agree exactly. This keeps the
last corner for the face normal. Smooth, textured, grass, shadowed and fully lit
passes use the original geometry. The [benchmarks](tests/benchmark/README.md)
exercise both paths.

### One pose for several tinted meshes

Use `render_parts_t` for adjacent rigid parts with one material, visibility bound,
light selection and coordinate system. Start with a zeroed builder and resident.
Call `render_parts_init(&parts, total_vertices, total_indices)`, then
`render_parts_append(&parts, &mesh, tint)` for each CPU mesh in draw order.
The GPU retains the geometry, UVs, tangents and tint. Release each input after
appending it. Only one part needs to be in CPU memory at a time.

On success `render_parts_finish(&parts, &storage, &root)` transfers the buffers.
Use `storage.mesh` with `batch.resident = &storage`, a null CPU instance pointer,
one instance and a conservative cell. Use unit scale and white root tint, move
or yaw the root with `render_resident_update`, and tint the whole shape through
the material. Check each result. On failure call `render_parts_deinit(&parts)`.
Call `render_resident_deinit(&storage)` once to release the mesh and its buffers.
The [Cybertruck drive](tests/benchmark/ORBIT.md) exercises the upload and movement.

For grass, use [grass_init](include/nn3d/grass.h) once with a current graphics context.
Set `grass = true`, choose `SCENE_CUTOUT` and pass wind direction, strength and elapsed seconds
in `pass.env`. Release the tuft with `grass_deinit` before closing the context. See the
[Rover example](examples/rover/turf.c) and its [preview](examples/rover/README.md#grass-preview).

### Streamed detail and authored foliage

For an upright scene mesh, set `scene_detail_t.wind_root_m` to the local Y of the base
and `wind_response` to a positive gain. The same wind inputs shear the drawable in
world XZ in proportion to height above the base. Author the mesh above that plane.
The queue uses the bent pose for frustum culling, shading and shadows. Distance and
detail thresholds use the rest pose so gusts cannot change levels. Views sampled at
the same time agree on motion. The scene, children, collision and replay stay unchanged.
Use `grass_upload_cards` to upload a denser tuft with a chosen number of leaf cards.
For a decoration outside simulation, call `scene_present_root` after each interpolation
with the same initially empty reference. Then set the drawable, material and detail.

To make higher detail optional, keep the **coarsest** rigid mesh on the node and attach
a [detail table](include/nn3d/scene.h) with a [mesh cache](include/nn3d/mesh_cache.h).
Call `scene_set_drawable` before `scene_set_detail` so the common bound can be validated.
Without a cache the original projected-radius thresholds and finest base mesh still apply.
Here is a three-level example with `cache` already initialized.

```c
scene_detail_t detail = {
    .cache = &cache, .count = 2, .max_error_px = 2, .radius_m = 1.5f,
    .levels = {{.slot = 0, .error_m = 0.02f}, {.slot = 1, .error_m = 0.08f}}
};
```

Slot 0 holds the finest mesh. Slot 1 holds a mesh within 2 cm of it. The permanent
drawable is within 8 cm. Supply the maximum local radius across all levels, including
missing ones. Each view estimates pixel error at the nearest depth of that sphere,
including scale and off-axis projection. It uses the existing five-percent hysteresis
band and falls back to the next coarser resident when a request cannot be met.

After drawing, call `render_requested_level(renderer, node_ref)` for the finest level
requested by either the main view or a mirror collected that frame. It returns
`SCENE_MAX_LODS` when neither requested a level. For a missing level, load its mesh
and pass its slot and payload size to `mesh_cache_admit`.
The caller owns scheduling, byte estimates, eviction order and device cleanup. The
budget covers admitted payloads only. On `MESH_ERR_LIMIT`, free the new upload or evict
another with `mesh_cache_evict` and release its handle before retrying. Keep permanent
meshes, upload scratch space and driver overhead in the game's own memory budget.

### Loading visible pages in the background

[mesh_stream.h](include/nn3d/mesh_stream.h) can own the cache and schedule its uploads.
One source corresponds to one slot. Supply a loose OBJ path or an asset pack path and
entry key. Choose a residency budget that fits both a promoted page and any coarser
resident meshes still needed by this frame. Keep the coarsest drawable permanently
available outside that budget.

```c
const mesh_source_t sources[] = {
    {.path = "assets/arch.obj"},
    {.path = "assets/near.pack", .key = "arch-trim.obj"}
};
mesh_stream_t *pages = NULL;
mesh_status_t status = mesh_stream_create(&pages, sources, 2, 128 * 1024);
if (status == MESH_OK)
    detail.cache = mesh_stream_cache(pages);
```

On success attach the detail table to your presentation nodes. After each successful
`render_draw`, call `mesh_stream_step(pages, renderer, presentation, 32 * 1024)`
on the context thread. This example allows up to 32 KiB of vertex and index data
per frame. The returned frame reports uploaded and evicted bytes, pending work,
discarded results and errors. An allowance of zero pauses new reads and uploads.
The budgets exclude file bytes, decoder scratch, the permanent mesh and driver overhead.

Each stream handles one read or decode at a time, preferring lower slot numbers.
Requests combine the main and reflected views. A coarser resident stays drawable
during promotion. Unused pages are evicted between draws. Files that fail to decode
are skipped until demand drops and returns. Pages too large for the current allowance
wait until both budgets can fit them, then load again. If demand disappears, a web
fetch is aborted and late results on either platform are discarded before upload.
Call `mesh_stream_destroy` on the original context before destroying it. This joins
the native thread, so an active file read may finish during shutdown.

For moving views, call `mesh_stream_step_ahead(pages, renderer, pass, motion)` instead.
Supply the completed render pass and a `mesh_lookahead_t` with world-space camera velocity
in `velocity_mps`, a `horizon_s` between zero and one, and the usual `upload_bytes`.
The forecast translates the main view at constant velocity, keeping the current orientation,
lens and object transforms. It uses nominal screen-error thresholds without changing draw
history. Stationary views and jumps beyond the far plane distance skip prediction.

A missing page requested by the main or reflected view blocks prediction, even if
the page is too large for the current budgets. Failed requests do not block it.
The worker can prepare one extra page within the usual upload and residency limits.
It picks the lowest candidate slot. If that hint fails or exceeds a budget, the worker
skips other candidates while the same slot remains selected. The returned `frame.status`
can report a hint error even when all visible pages are ready.

New demand discards unrelated work and releases unneeded pages. A native read already
in progress may finish first. A failed prediction gets a fresh attempt if the page
becomes visible.

For Emscripten, build the optional `nn3d_mesh_worker` target and serve
`nn3d_mesh_worker.js` beside the main script. Worker URLs are same-origin and
relative to that script's directory. Each request downloads a whole OBJ or pack,
bounded by the pack file limit. Choose small independent shards. See the
[Rover example](examples/rover/README.md#streamed-mesh-preview) for packaging.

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

For measured native runs, [compare two replays](docs/run-comparison.md) using a JSON spec.

The [headless replay test](tests/README.md#fixed-step-replay) shows a complete playback loop.

## Lighting a view

Keep local lights alive until `render_draw` returns. For example, to add a warm point and
a downward spot to an existing view, set `local_lights` on its `render_pass_t`.

```c
light_t lights[] = {
    {.type = LIGHT_POINT, .position = {0, 2, 0}, .color = {1, 0.7f, 0.4f},
     .intensity = 3, .range_m = 8},
    {.type = LIGHT_SPOT, .position = {2, 3, 0}, .direction = {0, -1, 0},
     .color = {1, 1, 1}, .intensity = 6, .range_m = 9, .inner_rad = 0.3f, .outer_rad = 0.6f}
};
pass.local_lights = (light_list_t){.lights = lights, .count = sizeof(lights) / sizeof(lights[0])};
```

Positions are in world metres. Use linear RGB and relative intensity at one metre. A light
falls off with inverse square distance, capped at 1 cm, and fades smoothly to zero at its
range. At the exact emitter position, the light strikes along the surface normal.
Spot angles are measured from the axis in radians. Only sunlight casts shadows.
Each individually drawn mesh receives up to `LIGHTS_PER_DRAW` nearby lights. The renderer
selects the lights closest to the mesh origin whose ranges overlap the draw queue's
bounding sphere. That sphere covers all levels of detail and includes the posed skin bounds.
Equal distances keep list order. If more lights overlap a mesh, its selection can change
abruptly as it moves. Large terrain meshes use their origin for the whole surface.
With 32 to 256 local lights, the renderer builds a world-space cluster index once per
draw, shared by the main and mirror views and lit prop cells. Three sets of 16 slice
masks reject distant emitters before the exact sphere test. These masks occupy 3 KiB
in the renderer and require no heap allocations. Shorter and larger lists use the
same linear selection as before, without truncating the list. After a successful
draw, compare `renderer.light_clusters.candidates` with
`renderer.light_clusters.queries * pass.local_lights.count` to measure the reduction
in sphere tests. Large overlapping ranges can still select the whole list.
See the [gate light example](examples/spaceship/README.md#run-from-this-checkout).

By default, instanced batches receive sun, sky and fog only.
Consecutive meshes in one view with the same ordered selection share a single
uniform upload. A zero count skips light selection and uses a program without a
local loop for ordinary meshes.

GGX materials apply the same normal, roughness, metallic and reflectance model to sunlight,
points and spots. Tint-only materials keep diffuse lighting. Sky, ambient and emission
contribute once per surface.

### Reusing shadow maps

Fixed maps skip casters whose posed bounds miss the light cube. Fitted cascades keep
casters beyond the near plane so an object toward the light can still shadow the view.
Neither test requires the caster to appear on camera.

By default every shadow tile is redrawn. Set `pass.env.shadow.cache_revision = 1`
when the mesh buffers and cutout textures stay unchanged, as in
[Spaceship](examples/spaceship/game.c). Change this nonzero value after editing
their contents, changing sampling state or reusing GL names, including across scenes
that share a renderer. A zero value disables reuse.

Each renderer keeps one atlas. It compares light projections and caster inputs,
including wind poses, selected meshes and alpha cutoffs. A moved caster invalidates
tiles intersecting either its previous or current bounds. Skinned casters always
refresh affected tiles because the palette can change in place. Changing the
receiver filter, bias or nonzero strength alone leaves depth intact.

## Surface and image controls

Start with [appearance_default()](include/nn3d/appearance.h). The view borrows the
settings until `render_draw` returns. Omitting `pass.appearance` gives the same defaults.

```c
appearance_t rain = appearance_default();
rain.surface.roughness = 0.65f;
rain.lighting.sun = 0.6f;
rain.lighting.light_props = true;
rain.water.tint = (vec3_t){0.5f, 0.75f, 1};
rain.water.ripple = 0.2f;
rain.image.saturation = 0.85f;
pass.appearance = &rain;
pass.time_s = elapsed_s;
```

Set `material.water = true` on each wet surface. The tint multiplies albedo and
ripples perturb the shading normal in world XZ. Neither changes geometry or collision.
To keep a particular object's response independent of the view, set
`material.override_surface = true` and supply `material.surface`, for example
`appearance_default().surface`. Apply the material with `scene_set_material`.

`lighting.sun` scales direct sunlight on meshes and `lighting.local` scales points and
spots. `lighting.sky` scales ambient and probe light, baked light, live bounce and local
proxy reflections. Proxies receive unweighted sunlight, so setting `sun` to zero can
still leave bounced sunlight on a surface. The weights leave the background, fog,
shadow map and material emission unchanged.

With `light_props` enabled, non-grass batches use the mesh shader for maps, GGX,
shadows, water and lighting. A view with local lights selects up to `LIGHTS_PER_DRAW`
emitters per visible cell and draws each cell separately. Smaller cells can improve
selection where many ranges overlap. Grass always uses unweighted sun and ambient light
with wrapped diffuse shading. Instanced props also use unweighted sun and ambient light
when `light_props` is false.

Image contrast and saturation follow tone mapping and precede sRGB, game effects and HUD.
Try [Rover's wet course](examples/rover/README.md) with `--wet-track`.

For [baked diffuse light, live bounce and local reflections](src/gfx/README.md#proxy-lighting),
set `pass.indirect` to a borrowed [indirect_t](include/nn3d/indirect.h). Each effect has an
independent strength. [Rover](examples/rover/README.md#proxy-lighting) demonstrates them in
the starting lane.

## Time of day

Use `daylight_sample` to drive an optional sky from the game's clock. The key table stays
with the game. Hours wrap at midnight, including the interval from the last key to the
first. Colours are linear RGB. The tilt is in radians and positive tilt moves the sun
towards negative Z at midday.

```c
const daylight_cfg_t cfg = {
    .keys = keys, .count = key_count, .sunrise_hour = sunrise_hour, .tilt_rad = tilt_rad
};
daylight_t sky = {0};
if (daylight_sample(&cfg, &sky, hour) == DAYLIGHT_OK) {
    pass.daylight = &sky;
    pass.env.sky_intensity = 1;
    status = render_draw(&renderer, &pass);
    pass.daylight = NULL;
}
```

The sample is borrowed during the draw. Its zenith and ground colours light upward and
downward surfaces. Sunlight and shadow strength fade at the horizon. The same gradient
and sun glow colour the sky and the fog. Material `fog_per_m` gives the density at world
height zero. Set `falloff_per_m` to zero for constant density. A null daylight pointer
keeps the clear background or cubemap and the original ambient and fog settings.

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
present, the most recent GPU time, draw calls, triangles, submitted instances and visible cells.
The [GPU harness](tests/gpu/profile.c) shows a working client. Measurements never feed back into
the fixed-step simulation.

For a spike, inspect `perf_summary_t.p95_ns` and `worst`. The latter retains all scopes
and counters for the slowest frame. `worst_index` counts from zero at the oldest retained frame.
`renderer.stats.stream_bytes` counts vertex and instance data streamed during `render_draw`.
Read `hud_draws` and `hud_bytes` after drawing the HUD and before the next `render_draw`.
The [Spaceship replay](examples/spaceship/README.md#inspect-a-flight) reports the slowest tick
and checks work limits without making test success depend on host speed.

## Web build

The same sources build for the browser with Emscripten (`brew install emscripten` on macOS).

```
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web
ctest --test-dir build-web --output-on-failure
```

The build uses Emscripten's SDL3 port and targets WebGL 2. CTest runs the core tests under Node.

Games with separate asset packages can [select a Lite browser build](src/platform/web_build.md)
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
