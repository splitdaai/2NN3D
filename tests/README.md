# Engine tests

`nn3d_core_test` links only the core library. Its module suites write small fixtures into the directory passed on the command line. Use `-DNN3D_HEADLESS=ON` to build without SDL or OpenGL, or use `ctest -LE gpu` to skip window tests in a full build.

`nn3d_gpu_test` is a public `game.h` client with its own camera, ridge, block and texture. It checks shadows, fog and post-processing individually against an all-off frame, samples lit and shadowed ground, checks the grayscale output, and requires byte-identical readback after bypass. It draws at 320 × 180 and 160 × 90 to exercise post-target resizing.

Set `pass.env.shadow.filtered = true` for a bilinear blend of four shadow comparisons.
The default uses the nearest texel. Both modes keep the same 1024 × 1024 depth map.
At each viewport size the harness checks that only filtered edges contain partially shaded
pixels, open slopes stay clear and zero strength bypasses shadows even with filtering selected.

The profiler tests feed synthetic timestamps into the core recorder. The GPU harness also draws
four measured frames so the driver can return timing results on later frames. It checks the
submission counts for the two meshes, the shadow and fullscreen passes, and reads back both panel
and text pixels. GPU time may read `n/a` until a result is available, or for the whole run when
the driver withholds the timer. The reference image is captured before the overlay is drawn.

![Performance overlay on the GPU test scene in Chrome](performance-overlay.png)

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

## Fixed-step replay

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

A PR that changes a golden shows the before and after images and explains the visible change.

## Run in Chrome

```sh
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release -DNN3D_BUILD_EXAMPLES=OFF
cmake --build build-web --target nn3d_gpu_test
python3 -m http.server 8000 --directory build-web/tests/gpu
```

Open [the harness](http://localhost:8000/nn3d_gpu_test.html) in Chrome. The page and the developer console report each check and the final verdict. The golden comparison is advisory on WebGL unless you open the page with `?strict=1`. Record the browser result in a PR that changes rendering.
