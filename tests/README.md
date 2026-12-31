# Engine tests

The [renderer benchmark](benchmark/README.md) defaults to the Orbit Rush Cybertruck on
Copper Wash. Run `--controls` for the five synthetic workloads. The example games keep
their independent CTest checks and reference images.

The headless quality tests feed synthetic work and cadence samples to the controller.
Checking `window_set_frame_budget` itself requires the GPU harness. The opaque window
owns an SDL window and GL context, and only a native swap without vsync uses the period.
On a display that refuses vsync, compare swap intervals at two requested budgets, then
pass zero to restore the fallback. With vsync or browser pacing, swap timing cannot
verify the software limit.

`nn3d_core_test` links only the core library. Its module suites write small fixtures into the directory passed on the command line. Use `-DNN3D_HEADLESS=ON` to build without SDL or OpenGL, or use `ctest -LE gpu` to skip window tests in a full build.

With `-DNN3D_DRAW_TRACE=ON`, `nn3d_trace_test` runs even in a headless build. A
deterministic timer checks all 100 draws of a long view interleaved with shorter
views, then checks that sampling restarts when the long view disappears.

`nn3d_gpu_test` is a public `game.h` client with its own camera, ridge, block and texture. It checks shadows, fog and post-processing individually against an all-off frame, samples lit and shadowed ground, checks the grayscale output, and requires byte-identical readback after bypass. It draws at 320 × 180 and 160 × 90 to exercise post-target resizing.

The renderer check starts a second renderer with three programs and prepares shadows,
local lighting and FXAA separately. It checks for reused links and no render target
allocation. Bad material, mesh and shader edits must leave the original red ridge
byte-identical. A valid post effect turns the ridge blue. Swapping the geometry and material
then replaces it with a smaller green block.

The local light test views the front face of the block as a white plane. It samples the
point light's range, the inner and outer spot cone and the overlap of two colours before
checking that a zero count restores the sunlit bytes even with a retained light list.
The switch scene keeps its sunlight, fog and shadows within one code when an out-of-reach
light selects the local program. A tinted receiver checks the predicted sum at full capacity.
Two adjacent receivers each need one different emitter, which checks for stale uniforms
when the count stays constant. The headless suite checks the distance window, cone
interpolation and per-mesh selection separately. A 256-light moving field compares
8,192 clustered selections to the linear scan, including the order of the selected
indices. Separate cases cover tangencies, outliers and linear fallbacks. The GPU test
compares every pixel with and without clustering before and after moving an emitter.

The indirect lighting check reads back a red baked field, green live sunlight bounced
onto a backlit plane and a blue reflection in front of another proxy. It checks the
combined result, a miss that retains the sky colour and byte-identical bypass. It repeats
on the local-light shader with a forced RGBA8 target. Headless checks cover the emitter's
solid angle, an opaque blocker, invalid inputs and cache keys after in-place edits.

A second plane check compares overlapping GGX point and spot emitters with an independent
half-angle prediction in floating point and forced RGBA8. The two channels isolate their
responses. The blue channel checks that sky and emission contribute once per fragment.

For GGX materials the GPU harness lights a white plane head-on. Half exposure avoids
clipping the reference. The rough dielectric must be within four sRGB codes of Lambert
at the centre and no pixel can exceed its Lambert counterpart. The polished metal must
brighten at the mirror direction and darken away from it. A flat normal map must restore
every byte, as must a zero normal scale. Separate X and Y tilts test which side of
the quad brightens with ordinary UVs, mirrored U and a reflected model. An unclipped
sample under a grazing light must agree with the CPU evaluation within two sRGB codes.
A black metal isolates the clearcoat highlight under both sun and local light.
Through glass, both sides of a split reflection sample the same opposite cube face.
On pure metal, changing transmission must preserve the entire framebuffer.
Single-texel linear maps exercise
green roughness and blue metallic independently in HDR and forced RGBA8. An additional
check loads the authored [Toy Car maps](assets/ToyCar/README.md). Only base colour uses sRGB.
The CPU tests exercise UV orientation, singular charts and generated frames on decoded
geometry. Split mirrored seams before computing tangents on a custom mesh.

The same switch table checks 4x scene MSAA at the block's left silhouette, FXAA on the
display image and anisotropic filtering on the mipmapped white texture. MSAA must introduce
intermediate colours while keeping the sky and the ground in front of the block within
one code of bypass. FXAA must change some pixels, fewer than 10% of the image, and preserve
the flat sky patch byte for byte. At the diagonal ridge its changes beyond dither must
average one to three pixels per row. Tracing across the edge spreads them over four or more.
The texture stays white at all filter settings, so the check reads the parameter back,
including a request beyond the reported limit and a reset. Both accessors must preserve
another texture's binding and reject cubemaps.

The temporal test moves the camera six pixels across a lit edge and checks reuse
at its new position. It doubles the geometry depth at fixed projected size to check
history rejection, samples partial coverage on a subpixel edge, and verifies fresh
frames after a cut, camera replacement, failed draw and resize. A 75% scene passes
through FXAA and post-processing at full output size. A 50% scene returns to MSAA.
Two sky probes check daylight ray directions at full and half resolution. Adaptive
draws verify that target replacement, pauses, stage profiling and cuts clear timing
evidence, including a pending GPU query from the resize.

For supersampling, a sloped edge crosses one column in sixteen rows. Its exact
pixel coverage equals its width at each row's midpoint. The harness decodes the
displayed sRGB values and compares both temporal modes against that area over
sixteen frames after warmup. It also checks rigid motion, target reuse and a
fresh frame when switching back to the shorter pattern.

The harness prints the actual sample count obtained with the scene framebuffer bound. WebGL
reports supported counts separately for each colour and depth format. A request for two
samples may be rounded up to four. A format with no shared count bypasses multisampling.
Headless tests cover exact, rounded, disjoint and device-limited count lists.
Switching between equivalent counts reuses the same framebuffer and renderbuffers.
With MSAA off, a height-only resize must release the three multisample objects. The
harness checks the saved names on the device after resizing and after teardown.

The generated two-joint bar compares an ordinary rigid upload with a weighted bind pose
byte for byte. It then bends the second joint by a quarter turn and checks silhouette
movement and both gained and lost shadow pixels on the white floor.
With the node outside both the frustum and the fitted shadow slices, a palette that
moves the bar into view must produce a colour draw and a caster per slice. The shadow
must darken the white floor in both the opaque and cutout passes. Removing the palette
restores rigid culling on the next frame.
Short, oversized, stale and duplicate skin bindings must fail before drawing.

The [crowd fixture](gpu/crowd.c) compares 48 individually skinned bars with one
instanced draw. The reference interpolates palettes on the CPU. Six frames cover
integer poses, fractional offsets, reverse playback and the loop seam. The RGBA
images must match byte for byte with identical triangle counts. The fixture also
checks malformed inputs, hiding and restoring actors and a stationary mirror
that must refresh when an actor behind the camera bends or moves.

The [CC0 SimpleSkin strip](assets/SimpleSkin/README.md) then plays for 60 fixed ticks
from the original glTF buffers. Its silhouette and shadow must both move.

The headless queue tests use a fixed projection to check ordering, state grouping,
distance and screen culls, level caps, hysteresis, node reuse and render target height.
They exercise independent error histories, byte limits, missing and evicted levels,
and an anchored reed under a reflected camera. Moving the camera or hiding the
occluding face must reveal the target without dropping its shadow.
The GPU queue check reads pixels at
the base and tip of a moving quad, then evicts it and compares the fallback frame
byte for byte. A second card behind the camera appears only in a planar reflection.
Its reflected tip changes sides while its base stays fixed, and two identical
frames reuse one capture.

The inspector check follows reduced geometry and hidden nodes across slot reuse.
With a window, the GPU test reads the projected marker and panel, checks HUD work
is counted separately, then requires an exact match after omitting the overlay.

An animated mesh crosses a screen threshold when posed. A coarse mesh with an
incompatible joint count must fail before either pass starts.
The GPU checks expect two albedo binds for 20 alternating draws. Blends at different
depths produce identical pixels in either insertion order. At equal depth they follow
scene order even when texture names descend. An opaque quad hides the layer behind it.
Both passes submit the same cutout triangle. A second quad receives light through
its gap and a shadow under the solid board. The same fixed and fitted views must
match byte for byte with no caster draws on a cache hit. Moving the fixed cube
away removes the caster draw. Changing only the far cascade refreshes one tile,
preserves the near tile and matches a forced redraw of both. With subregions enabled,
an off-camera caster moves its shadow across the gap and then disappears. Each
filtered frame must match a full redraw byte for byte, preserve the board shadow
and skip a distant caster in the same tile. The headless checks
cover projection changes, moved and removed casters, skins, mesh selection,
cutouts, atlas layout and explicit resource revisions.
See the [Rover camera tour](../examples/rover/README.md#compare-the-two-presets)
for matching native and WebGL 2 frame samples.

The [WebGL 2 comparison](benchmark/README.md) measures the instance pass against a
streaming control, Three.js and Babylon.js. It includes deterministic scenes,
per-frame samples, triangle counts and matched image checks.

The grass check scatters 20,736 tufts across 36 cells. It verifies draw counts, wind
motion, repeatable captures, shadow reception and fully culled batches. It compares
resident and streamed spans across views, replaces both a subrange and a whole buffer,
and checks that returning from opaque rendering restores alpha cutouts. It also checks
fallbacks with sync disabled and fills all rotating upload slots. On later game frames
it draws different cells and requires slot reuse within 32 frames, comparing every
pixel with ordinary uploads. Compare the
`Grass off` and `Grass on` lines from the same run on desktop or WebGL 2. Each reports
the mean of 32 frames at 320 × 180 with a single final readback and no swap. Use **G**
in [Rover](../examples/rover/README.md#grass-preview) to watch the cell counts change.
An isolated quad checks wind displacement at the frustum edge, shrink distance, scale,
yaw, face culling, alpha cutoff and lighting. The opaque version stays fixed in wind.
The fixture also compares sequential and indexed draws with distance fading, then
checks that a mixed batch samples its blue texture after a white pass.
An off-camera caster shadows that instance in the second cascade. The check also verifies
the tile tint and that both effects disappear beyond the final split.
The core tests pin the scatter hash and check that changing an exclusion leaves all
other samples untouched.

Set `pass.env.shadow.filtered = true` for a bilinear blend of four shadow comparisons.
The default uses the nearest texel. Both modes keep the same 1024 × 1024 depth map.
At each viewport size the harness checks that only filtered edges contain partially shaded
pixels, open slopes stay clear and zero strength bypasses shadows even with filtering selected.
The edge check allows one code of dither between unshadowed samples on the same surface,
then measures the shadow against that pixel's own unshadowed colour.

The output check loads the same grey bytes as sRGB and linear data. It compares exposure,
direct and ambient highlights, ACES and AgX before and after forcing the 8-bit path.
It doubles the intensity of a grey cubemap under a fixed exposure. An orange sun lights
the white ridge, where a flat patch at half green must contain both adjacent display
codes (187 and 188) and no others.
A scene target without floating point clips values above one before tone mapping.
Invalid light, gain or tone settings must fail before drawing. The harness also checks
that invalid dimensions, short pixel buffers and unknown texture colour spaces fail
before upload.

The bloom check samples just outside a small quad at intensities 8 and 0.5. Both must
produce a halo on a floating-point target. Zero strength and the RGBA8 fallback must
match the unfiltered frame byte for byte. A timed half-size vignette tests the stage
inputs and output scale. A uniform 17 × 9 field must remain within one code value
at full bloom strength. At each resize the harness checks the recorded texture,
framebuffer and renderbuffer names against the driver, accounting for name reuse.
After teardown none may still be live.

The render graph checks verify that two branches can share an earlier effect after an
unused stage disappears. The GPU harness compares the FXAA result byte for byte with
a chain containing three disconnected draws. It checks both channels of a two-input
composite, the active target count and rejection of invalid dependencies.

The cascade check moves the camera, block and slope together by 0, 200, 512 and -1024 m.
Both nearest and filtered shadows must darken the same patch, leaving the exposed slope and
crest unchanged. The harness subtracts the bypass counters for two, three and four 512-pixel
tiles. With both meshes in every tile, each tile adds two caster draws and 24 triangles.
Moving the ridge into just the last tile or beyond all four reduces the caster draws to five
or four. Setting strength to zero must restore the bypass image and counters even with debug
tint. A separate check moves the block 200 m toward the light. Its shadow must stay on
the same patch in fitted mode and disappear in fixed mode. The harness also switches
between 512-pixel tiles and the default 1024-pixel tiles to exercise atlas resizing.

The headless suite covers split order, tight sphere bounds for both narrow and wide
lenses, corner containment, snapping, rotation and invalid inputs. Both suites check
that the fitted tiles follow the chase camera's wider field of view.

The profiler tests feed synthetic timestamps into the core recorder. The GPU harness also draws
four measured frames so the driver can return timing results on later frames. It checks the
submission counts for the two meshes, the shadow and fullscreen passes, and reads back both panel
and text pixels. GPU time may read `n/a` until a result is available, or for the whole run when
the driver withholds the timer. The reference image is captured before the overlay is drawn.

![Performance overlay on the GPU test scene in Chrome](performance-overlay.png)

## Audio mixer

The headless harness renders float stereo buffers in `test_mixer.c`. The full native build
runs `ctest --test-dir build -R nn3d_audio_device -V` using SDL's dummy output. The test
checks that a 16-bit stereo WAV retains separate left and right samples. It then
generates an 8-bit, 24 kHz mono WAV. Before starting output, the test requires the device
to reject a longer view, a false stereo flag and a variant backed by unrelated storage.
Silent loops exercise moving and stopping a voice before and after the callback, including
an out-of-range request that the mixer rejects. The test then plays the valid sound twice,
checks that two voices were active at once and waits until
both finish and another output block passes.

For a full Emscripten build serve the build directory over HTTP, visit `tests/audio/`
and press **Play two voices**. After the first pass, switch tabs and return. A second pair
must finish without another click. The page reports both results in sequence.

The SDL 3.4.2 Emscripten backend uses a main-thread ScriptProcessor callback. Its
default Web Audio block is twice SDL's normal frame count, 2048 at 44.1 and 48 kHz.
The input byte request can differ when SDL resamples. The mixer uses the requested
byte count and renders in chunks of at most 256 frames. Native callbacks can run
concurrently with game code. The playback queue shares SDL's stream lock, while file
loading and conversion run on the game thread outside the lock.

## Seeded properties and OBJ fuzzing

Run `ctest --test-dir build -R 'nn3d_property_|nn3d_obj_corpus_test' -V` for the property
counts and corpus results. The three seeds in `tests/CMakeLists.txt` run on every CTest build,
including under Node. To try another nonzero 32-bit seed, run
`./build/tests/nn3d_property_test 0x13579bdf`. Keep any seed that exposes a bug in the CMake list.

The scene test tracks each node lifetime independently of the engine's generation values. The
physics test drops spheres and boxes on generated heightfields and checks position, velocity,
terrain clearance and horizontal speed after every solver step. The math test normalizes each
quaternion twice and checks that rotating a vector preserves its length. Every seed must include
slot reuse, stale-reference rejection after reuse, landings, capped speeds and nontrivial rotations.
The fixed seeds cover a regression where hitting a slope pushed a body past its speed cap.

The [libFuzzer](https://llvm.org/docs/LibFuzzer.html) target takes an OBJ byte span, checks the
returned mesh, and frees it. It runs without a window or file I/O in the callback. Use native
Clang with the compiler-rt libFuzzer, AddressSanitizer and UndefinedBehaviorSanitizer runtimes.

```sh
cmake -S . -B build-fuzz -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DNN3D_HEADLESS=ON -DNN3D_BUILD_FUZZERS=ON -DNN3D_BUILD_TESTS=OFF
cmake --build build-fuzz --target nn3d_fuzz_obj --parallel
mkdir -p build-fuzz/obj-work
./build-fuzz/tests/fuzz/nn3d_fuzz_obj -max_total_time=60 build-fuzz/obj-work tests/fuzz/corpus/obj
```

The first corpus directory receives generated inputs. The tracked directory supplies the initial
OBJ cases. To retain a regression, add the smallest representative OBJ there with a `.valid.obj`
or `.reject.obj` suffix. Normal CTest discovers the file and checks the expected parse outcome.
Add a future loader with `nn3d_add_fuzzer` in `tests/fuzz/CMakeLists.txt` and give it its own
corpus. The single CI fuzz step runs each registered target for about 30 seconds.

`smoke_nn3d_fuzz_asset_pack` exercises the path-based loader using temporary local files.
Its [tracked seed](fuzz/corpus/asset_pack/two-entries.pack) contains `first.bin` and
`second.bin` with the corresponding ASCII payloads `first` and `second`.
Recreate it with `write_pack` from [the pack writer](../tools/asset_pack.py). The
loader's index and read checks also run in the ordinary core suite.

## glTF scene checks

The [fixtures](assets/gltf/README.md) exercise embedded and external buffers, hierarchy,
all three unsigned index widths, mirrored UVs, texture references and failed placement.
The frame test clears every tangent in a copy of the Blender marker, regenerates the
frames and compares handedness against each exported vertex. The GPU harness
loads `block.glb` with an embedded four-texel image. Its upper-left texel times the imported
base-colour factor matches the original block tint in the existing llvmpipe golden.
The switch tests keep that block on Lambert. The GGX check imports the embedded triangle,
verifies that its four texture views share two GPU uploads, then samples both through
emission with the lights off. The linear view must read brighter than the sRGB view.

The headless [animation tests](test_animation.c) cover key sampling, loop boundaries,
shortest-arc rotations, interruption and planar root motion. [Imported rig tests](test_rig.c)
check bind identity, two complete loops at 60 Hz, the strip's tip at one second, expanded
corner weights and a reversed joint list with non-unit weights. Joint poses consume no
scene slots. A short placement span leaves the scene untouched.

To run the in-memory glTF loader through libFuzzer, configure the Clang build above
and run `cmake --build build-fuzz --target smoke_nn3d_fuzz_gltf`. CMake copies the binary
block from `tests/assets/gltf/` into the build directory alongside the generated inputs.
The self-contained JSON triangle lives in `tests/fuzz/corpus/gltf/`.

## JSON world validation

The core tests check the manifest version, paths, transforms and size limits, then
verify that failed placements preserve a populated scene. To fuzz the parser with
the checked-in world corpus, run
`cmake --build build-fuzz --target smoke_nn3d_fuzz_world` from the Clang build above.

## Spatial queries

The [headless spatial checks](test_spatial.c) compare query order with a direct
scan and verify contact order after either body moves. Configure a native headless
build to exercise the direct fallback. The last sphere must collide with the
first and move away from it. Allow extra local checkpoint space for the trigger
pairs in this larger world.

```sh
cmake -S . -B build-spatial -DNN3D_HEADLESS=ON -DNN3D_SCENE_MAX_NODES=257 \
    -DNN3D_PHYSICS_MAX_BODIES=257 -DNN3D_PREDICTION_STATE_BYTES=320
cmake --build build-spatial --target nn3d_core_test
ctest --test-dir build-spatial -R '^nn3d_core_test$' --output-on-failure
```

## Fixed-step replay

`nn3d_jobs_test` compares nine independent flight paths against serial gate crossing times,
then compares physics worlds against serial replay hashes and event order at every tick.
It also checks shared scene rejection, bounded batches, failure order, reentrancy and
worker shutdown. Run with `-DNN3D_JOB_THREADS=OFF` to check the serial fallback.

`nn3d_compare_runs_test` checks the [comparison tool](../docs/run-comparison.md) on synthetic
records without a display. The native `rover_duplicate_actions_test` rejects duplicate IDs
before opening a window. The GPU test `rover_compare_test` records the actual pair.

`ctest --test-dir build -R nn3d_replay_test -V` plays [300 recorded steps](replay/push-jump.nnrp)
on a flat heightfield. A controller moves, pushes a dynamic box and jumps. The test verifies raw
FNV-1a hashes at all 300 ticks between two frame schedules and against a checked-in hash every
60 ticks. It also checks finite transforms and velocities, terrain contact slop and horizontal
speed caps at every tick. Changing the final forward axis must change the final hash.

The headless core suite also feeds keyboard and mouse events to a live physics controller, saves
its four-tick recording, reloads it and checks the raw hash at each tick under a different frame
schedule. A separate test advances a real chase camera with the simulation held still. The
full-scene hash changes as the camera extends, while the hash over the gameplay nodes stays fixed.

The 300-tick test runs under Node with `emcmake cmake -S . -B build-replay-web -DNN3D_HEADLESS=ON`,
followed by `cmake --build build-replay-web` and `ctest --test-dir build-replay-web -R replay -V`.
Core compiles with `-ffp-contract=off`. The fixture's step path uses `sinf` and `cosf` for look,
`sqrtf` for lengths and normals, and `fabsf` for box contacts. The test compares exact bits.
Matching this fixture does not establish cross-platform agreement for every possible input.

Version 1 uses little-endian 32-bit words. Its header contains the four bytes `NNRP`, version,
binary32 step seconds, action count and step count. Each row contains an action press bitmask,
absolute yaw and pitch in radians, then one binary32 axis per action. There is no padding or
trailer. [The fixture generator](replay/make_fixture.py) writes these bytes independently of the
C codec. Run it with Python 3 to reproduce the input. The checkpoint values in
[the driver](replay/driver.c) change separately and should be reviewed for simulation changes.

## Native and browser clients in one room

Run this optional check on macOS or Linux with Emscripten, Python 3 and Playwright
with Chromium. The regular CTest suites do not require Playwright. From the repository
root with the Emscripten environment active, run

```sh
python3 -m pip install playwright
python3 -m playwright install chromium
cmake -S . -B build-room -DNN3D_HEADLESS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-room --target nn3d_server_reference nn3d_room_client
emcmake cmake -S . -B build-room-web -DNN3D_HEADLESS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-room-web --target nn3d_room_client
python3 tests/net/room.py build-room build-room-web
```

Pass `--chromium /path/to/chromium` to use an existing executable. The runner supplies
the HTML, JS and Wasm from local files and grants loopback access to `http://localhost`
in a temporary browser context. Both clients use real sockets on ephemeral loopback ports.
Each client wait times out after five seconds. The runner closes the browser and stops
the child processes on success or failure.

The native player drives forward over UDP. The browser player reverses over WebSocket.
Both repeat their input before committing it. The server takes one 60 Hz physics step
per pair of commits and fails on a second accepted drive. The browser then reconnects
and sends its old session's next input before the second round. Only its owner changes.

Each `STATE` line lists the latest acknowledged sequence and authoritative tick, followed
by node slot, node generation, owner generation and Z position for each player. The two
state payloads must match exactly. At 1 m/s² from rest the expected distances are
1/3600 m and 3/3600 m, with 0.0000001 m tolerance. The clients consume snapshots directly.
For prediction, reconciliation error and seeded packet loss, run
[Rover's two-driver practice](../examples/rover/README.md#two-driver-practice).

## Spaceship application checks

Both games register checks when `NN3D_BUILD_EXAMPLES` and `NN3D_BUILD_TESTS` are enabled.
Run `ctest --test-dir build -R '^spaceship_' --output-on-failure` for the flight example.

- The pilot, course, windsock and network session checks run headless, including under Node in a WebAssembly
  build. They use the game's flight controls, [route](../examples/spaceship/assets/route.txt)
  and wind response.
- The native audio check plays the camera cue through SDL's dummy driver.
- The native GPU check `spaceship_inspector_test` [replays a flight twice](../examples/spaceship/README.md#inspect-a-flight)
  and checks every gameplay hash, per-tick work bounds and final RGB equality.
- The other native window checks cover the hull and HUD, scripted flight and reset,
  desktop preview with F5, grayscale rendering, clustered gate lights, hull occlusion,
  adaptive scaling with temporal antialiasing, rigid motion vectors and temporal
  supersampling. Multiplayer checks cover two pilots
  switching seats on a loopback link and delayed reconciliation with historical queries.

Without a display, exclude the windowed checks and the flight replay with `-LE gpu`.

For a browser check, build the
[WebAssembly client](../examples/spaceship/README.md#run-from-this-checkout) with window
support. The following command uses Python Playwright and Chromium from the repository root.

```sh
python3 examples/spaceship/tests/browser.py build-web/examples/spaceship
```

Pass `--chromium /path/to/chromium` to select a browser executable. The check serves only
the four local build files through Playwright. It checks mouse look with a stationary clock,
simulates overlapping focus and tab changes during boost, then holds W through the first gate.
It uses `WEBGL_lose_context` twice to verify that the ship reappears, progress survives and
thrust releases. It also tests R to reset and the reload button during a third interruption.

## Run without the examples

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DNN3D_BUILD_EXAMPLES=OFF
cmake --build build --parallel
ctest --test-dir build -R nn3d_gpu_test -V
```

The harness finds its bundled inputs beside the executable, so you can run it from any directory. CTest runs it from the build root. On Linux without a display, use the Xvfb environment below. CI requests Mesa llvmpipe and logs the actual renderer and golden verdict. A native run with `GALLIUM_DRIVER=llvmpipe` fails if GL reports another renderer. Other desktop drivers normally report the difference as advisory. Pass `--strict` to enforce the same limits there.

## Review or regenerate the golden

The reference is one opaque, top-down 320 × 180 PPM of the shadowed scene with ground fog. The comparison includes alpha (implicitly 255 in the reference). A maximum channel difference above 8 fails. More than 24 pixels with any channel difference above 1 also fails. The harness writes `llvmpipe-diff.ppm` in the working directory on a failed comparison. Black means unchanged. Each differing channel is amplified 16×, and an alpha error shows in all three channels. CI attaches the image to the failed display run.

To record a replacement on Linux, use the same SDL3, Mesa and Xvfb packages as CI. From the repository root, after building, run

```sh
export SDL_VIDEO_DRIVER=x11 SDL_VIDEO_FORCE_EGL=1
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
(cd build/tests/gpu && xvfb-run -a ./nn3d_gpu_test --write-golden)
```

Recording writes a review copy and requires the actual GL renderer to identify as llvmpipe. Inspect the old and new images first. If the change is intended, replace the reference and rerun the comparison.

```sh
cp build/tests/gpu/llvmpipe-new.ppm tests/gpu/assets/llvmpipe.ppm
cmake --build build
xvfb-run -a ctest --test-dir build -R nn3d_gpu_test -V
```

The daylight checks compare the noon horizon to fogged ground. Midnight must use fewer
draws than noon and match the pixels and draw count with shadows disabled. With the sun
off, the harness checks the horizon and a white block's top and side at full and quarter
sky intensity. A black wall isolates fog opacity for horizontal, ascending and descending
rays, which are compared to the CPU integral. The Mesa command also produces
`noon-new.ppm` and `midnight-new.ppm`. Review both images, then stage them separately.
Leave the shadowed-scene reference alone when adding only the two daylight references.

```sh
cp build/tests/gpu/noon-new.ppm tests/gpu/assets/noon.ppm
cp build/tests/gpu/midnight-new.ppm tests/gpu/assets/midnight.ppm
cmake -S . -B build
cmake --build build
xvfb-run -a ctest --test-dir build -R nn3d_gpu_test -V
```

The desktop and web harnesses load all three references. A missing reference fails
the run. Each comparison uses the same pixel budget and per-channel thresholds.

A PR that changes a golden shows the before and after images and explains the visible change.

## Wasm transforms

`NN3D_WASM_SIMD` is off by default. With Emscripten it enables SIMD128 only for
`src/core/mat.c`. Release builds can vectorize across the rows of a matrix product
without changing the ordered additions within each dot product. Native builds ignore
the switch. The WebAssembly test keeps its reference calculation scalar and checks all
16 results byte for byte across 16,384 pairs of poses plus two products covering
cancellation, signed zero and subnormals.

After activating the SDK, run these commands from the repository root.

```sh
for mode in OFF ON; do
    build="build-matrix-$mode"
    emcmake cmake -S . -B "$build" -DNN3D_HEADLESS=ON -DCMAKE_BUILD_TYPE=Release \
        -DNN3D_WASM_SIMD="$mode"
    cmake --build "$build" --target nn3d_matrix_test
    node "$build/tests/nn3d_matrix_test.js" --time
done
```

The optional timing loop composes a 128-joint hierarchy under a moving root and
projects its children. Compare corresponding checksums and repeat with the order
reversed. Timings cover matrix products and their call overhead in Node. They give
no estimate of total browser frame time. CTest only enforces arithmetic agreement.

## Run in Chrome

```sh
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release -DNN3D_BUILD_EXAMPLES=OFF
cmake --build build-web --target nn3d_gpu_test
python3 -m http.server 8000 --directory build-web/tests/gpu
```

Open [the harness](http://localhost:8000/nn3d_gpu_test.html) in Chrome. The page and the developer console report each check and the final verdict. The golden comparison is advisory on WebGL unless you open the page with `?strict=1`. Record the browser result in a PR that changes rendering.

## Mesh streaming

`nn3d_core_test` checks packed OBJ reads and shared visibility requests.
The native `nn3d_gpu_test` exercises worker shutdown, stale generations, mirror-only
requests, hard residency limits, retry after a small upload allowance, and recovery
from an oversized OBJ. It uses a real context for upload and eviction.

[Serve the streaming Rover package](../examples/rover/README.md#streamed-mesh-preview)
and use Python Playwright with Chromium installed, or set `CHROMIUM` to its executable.

```sh
python3 tests/gpu/mesh_stream.py http://127.0.0.1:8765/rover.html
```

The browser check cancels a stalled request and decodes the next one on the same
worker. It then observes WebGL draw counts for the full page and for the fallback
after returning HTTP 404 for the finest mesh.

## Headless preferences

Run `ctest --test-dir build -R preferences --output-on-failure` without a window.
`nn3d_preferences_test` links only the core library and checks document round trips,
unknown fields, version and concurrent changes, and the 4096-byte limit.
It also checks read-before-write order, persistence and disabled saves using callbacks.
`nn3d_preferences_adapter_test` exercises path resolution, host failures, conflicts
and the 4096/4097-byte boundary using a memory host. Neither test needs examples.
With examples enabled, `rover_preferences_test` drives the shipped pause menu
and checks keyboard remaps, invalid bindings and restoration after reload.

## Browser preferences

Build and [serve Rover](../examples/rover/README.md#browser) with examples enabled.
Use a Python environment with Playwright and its Chromium browser installed, or
set `CHROMIUM` to a compatible executable. Run

```sh
python3 tests/storage/browser.py http://127.0.0.1:8765/rover.html
```

The check uses a fresh browser profile. It restores camera and keyboard remaps
across reloads and new pages, including swaps and older camera-only settings.
It checks that restoration fires no bound action, exercises failed writes, failed
readback and denied storage, and verifies that malformed, reserved, duplicate,
newer and oversized preferences survive a camera change, including when a second
tab writes an incompatible value during play.

## WebGPU instance comparison

Build the optional test with Emscripten and run it with Python Playwright and a
WebGPU-capable Chrome. The test uses a [fixed hull fixture](assets/formation/README.md).
The wasm CI job builds the comparison. Run the pixel and ID checks locally
with the commands below. Neither example needs to be built.

```sh
emcmake cmake -S . -B build-web -DNN3D_BUILD_TESTS=ON -DNN3D_BUILD_EXAMPLES=OFF
cmake --build build-web --target formation
python3 -B tests/gpu/web_instances.py build-web/tests/gpu
```

The test compares every RGBA pixel and the ordered visible instance IDs for 18 views
in both single and split draws. The split uses two mesh radii with compensating scales.
Checks include a resize, an empty view and a coplanar leader that must lose the depth
tie when its batch is submitted first. A repeated batch checks that visibility counts
survive reuse. The test also denies the adapter request to verify WebGL 2 fallback. If rasterization differs across drivers, inspect the differing
pixels before comparing speed.

For manual inspection, serve the same directory on localhost and open
`formation.html` for WebGL 2 or `formation.html?webgpu` to request WebGPU.
Pan the camera and toggle the leader to expose the instance below it.

### WebGPU host timings

Use the same Release build of `formation` and a quiet GPU. The checkout needs the
fork commit `d8b1b50c9f7c0e2c89701954f0a55ec8bee8f207` in its local Git history.
The script reads the original host and WGSL from it without changing the checkout.

```sh
python3 -B tests/gpu/time_instances.py build-web/tests/gpu --json build-web/times.json
```

The four runs use the same 32,768 resident hulls at 960 × 540. The unculled
control seeds the original indirect count and all instance IDs once, omitting the
compute pass. The other runs use the original single-batch host, the new host
with one batch and the new host with eight consecutive batches. The last run
uses eight copies of the same mesh to isolate the cost of multiple draw groups.
All use the same shading, depth and display passes.

Before timing each route the test compares every pixel and checks the ordered IDs
for all 12 camera positions against an independent sphere test or the identity
list for the control. The fleet stays within the vertical and depth planes.
Panning horizontally gives roughly 86%, 50% and 9% visibility. After a warmup
the starting host rotates at every position. Four cycles give 192 samples per
host per route. Use `--cycles 1` for a smoke check. Repeat the full run before
interpreting differences.

Submit time covers host drawing through queue submission, starting after Wasm
marshaling. Completion time starts at the same point and includes the wait for
`queue.onSubmittedWorkDone()` before the next sample. Both are wall times in
milliseconds. They include browser overhead and exclude image and ID readback.
They measure this isolated pass, not GPU timestamps or whole-game performance.
