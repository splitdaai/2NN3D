# Orbit Rush · Copper Wash

The default local renderer benchmark uses the Steel Cybertruck (vehicle 28), a section of the
original Free Roam terrain and the game's 120 Hz driving model. The inputs come
from a **trusted local Orbit Rush checkout**. The extractor executes game code in
Node. Its VM context isolates global names and offers no security boundary.

The renderer comparison and the full-engine test answer different questions.
The first compares the resident 2NN3D path, Three.js and Babylon.js with the
same opaque geometry, camera, lighting and shader. The streaming control keeps
the reference revision's general shader and original draw layout for pixel
checks. The second drives the production C renderer across revisions, including
material, shadow, reflection, antialiasing and output passes. Keep timings
from these two modes separate.

## Prepare the local drive

From `tests/benchmark`, install the pinned dependencies as described in
[the benchmark guide](README.md). The reference input revision is
`4b9b22049640d13b4753a8b34452debb8e8666ce`. Set `ORBIT_DIR` to the root of that
checkout. Keep the generated pack, game sources and output images local.

```sh
mkdir -p build
node orbit.mjs "$ORBIT_DIR" build/orbit.bin
```

The extractor refuses to overwrite the pack. Each generation prints the route
length in frames, triangle counts and file digest. The pack contains indexed
up to 56 meshes, display tints, finish parameters and 640 pose and camera samples.
A precomputed drive removes simulation variance from the comparison. The route
covers about 296 m from Copper Wash towards Sunstone Arch. It includes the truck's
wheel and body detail, roof rack, traction boards, trail, rocks and saguaros.

This is a slice of the game. It uses a limited opaque palette, a common steel
finish to avoid per-triangle gradients, sampled terrain and rigid yaw-only vehicle
poses. Wheels retain their geometry and fixed pivots. Wheel spin, body pitch and
roll, translucent foliage cards, text, dust, UI, sky textures, live reflections
and the full game material pipeline are outside the test.

## Compare renderer submissions

Use a fresh output directory. The program checks that the pack still matches
the build manifest. Omit the Metal override on other platforms.

```sh
node build.mjs 12459fdab2e93e73c3634f4d8b8dc4887d4b7b54 --orbit
python3 -B run.py --channel chrome --angle metal --out results/copper
python3 -B replay.py results/copper/results.json
python3 -B report.py results/copper
python3 -B strict.py results/copper/results.json
```

All three optimized adapters group adjacent meshes with a common pose. For the
reference pack this gives one moving draw for 22 truck parts and one fixed draw
for 27 terrain parts. Per-vertex RGB preserves the source colours. Each frame
updates a single 32-byte pose. The unmodified streaming control still submits
49 draws. Both configurations retain the full 184,023 triangles in source order.
Build with `--separate` to compare the original 49 draws in all four adapters.
Keep grouped and separate results in different campaigns.

## Compare textured terrain

Build with `--orbit --textured` for a separate comparison. This adds the production
drive's 512×512 sRGB grit tile, projected UVs, repeat wrapping and trilinear
filtering to the stationary scenery. The truck samples a white texture and keeps
its vertex colours. The three contenders use the same production textured
instance shader. Geometry, camera, lighting, fog, pose updates and grouping
stay fixed. This pass still excludes the full renderer's shadows, reflections,
material response and final display transform.

```sh
node build.mjs 12459fdab2e93e73c3634f4d8b8dc4887d4b7b54 --orbit --textured
for run in grit-a grit-b; do
  python3 -B run.py --channel chrome --angle metal --pacing 640 --out "results/$run"
  python3 -B replay.py "results/$run/results.json"
  python3 -B report.py "results/$run"
done
python3 -B strict.py --lead results/grit-a/results.json results/grit-b/results.json
```

The build compiles the tile generator with a host C compiler and records a
digest for the raw pixels. Before scoring, an untimed audit checks both bound
albedos, their sRGB encoding and level-zero bytes, the sampler settings,
an opaque nonblack texel at each of the nine smaller mip levels, and the first
terrain batch's uploaded UVs. The 640 paced frames cover one whole
route per round. The default 64 cover its first tenth. Keep textured and
white campaigns separate. Rebuild without `--textured` to run `--controls`.

## Route coverage

Use `--controls` in a separate output directory for the five synthetic scenes.
The timed sequence covers
all 640 positions. A separate paced sequence starts again at zero. The pixel
replay verifies both sequences in order, including the transition. The strict
verdict applies only to this route on this device.

## Compare material batching

Build the same revision twice with the native commands below. Give the first
CMake configuration `-DNN3D_DRIVE_TINTS=OFF` (the default) and the second
`-DNN3D_DRIVE_TINTS=ON`. Use separate build and output directories and one
unchanged pack. The second build needs the multipart scene drawable API and
`NN3D_WITH_INSTANCES=ON`. The option affects the full drive only.

The driver combines consecutive parts sharing the same pose, texture, roughness
and metalness. The source pack above yields eight moving groups and one terrain
group. The single-piece finish uses its original mesh. Two shadow cascades and
the colour pass submit 552,072 triangles per frame, including the three fullscreen
triangles. Draws fall from 150 to 30. The per-vertex colours use an extra 16 GPU
bytes per vertex on grouped parts. That is 3,385,280 bytes (3.23 MiB) for
211,580 vertices on this route. The loader stages one part at a time.

Add `--check-batching` to `drive_compare.py` to require equal triangle counts
and fewer draws at **every** corresponding frame. This detects accidentally
building both binaries in the same mode. Use it only for this comparison.
Check visual results separately and retain the raw timings.

## Compare native engine revisions

Use the same fixture and harness for every revision. From `tests/benchmark`,
set `BASE` and `CHANGE` to the source roots of the revisions to compare.
Use a C11 toolchain, CMake 3.19 or newer, SDL3, OpenGL 3.3 and a real display.
Set `CMAKE_PREFIX_PATH` if SDL is outside the default search path.

```sh
for label in base change; do
  src="$BASE"
  if [ "$label" = change ]; then src="$CHANGE"; fi
  cmake -S "$src" -B "build/$label" -DCMAKE_BUILD_TYPE=Release \
    -DNN3D_BUILD_EXAMPLES=OFF -DNN3D_BUILD_TESTS=OFF \
    -DCMAKE_PROJECT_INCLUDE="$PWD/drive.cmake"
  cmake --build "build/$label" --target orbit_drive --parallel
  mkdir -p "results/$label"
  "build/$label/orbit_drive" build/orbit.bin "results/$label"
done
python3 -B drive_compare.py --reference results/base --out results/comparison.json \
  change=results/change
```

Use a new empty directory for each executable. The fixture expects little-endian
binary32 data. The harness requests 4× MSAA at 960 × 540. Check the actual
sample count and renderer printed by each executable. It renders with GGX,
two filtered shadow cascades, procedural daylight, a static reflection probe,
generated ground detail, FXAA and ACES tone mapping. It records CPU submission,
elapsed wall time through a one-pixel read, draw calls and triangle counts.
Window swaps and the five full-image captures are outside the timed interval.
Each CSV covers 640 frames after 48 warmup frames.

Pass multiple `label=directory` arguments to compare more revisions. The tool
validates the cadence of frame IDs and image payloads, checks the five captures
at frames 0, 61, 137, 240 and 480 against the baseline, and records differing
pixels. Its exit code is 0 for exact matches, 1 for visual differences and 2
for invalid inputs. A single run per build checks compatibility. Repeat in
balanced order to investigate timing differences. The test cannot establish
performance of features it never activates.

### Full native image replay

Use the same harness from this checkout to build both drivers as above.
To check every RGBA frame, run the following with a new output directory.

```sh
python3 -B drive_replay.py build/orbit.bin build/base/orbit_drive build/change/orbit_drive \
  --out results/full
```

The drivers run one at a time. Each repeats the route after timing and sends
640 uncompressed frames through a pipe. The verifier hashes them as they arrive
and keeps the five ordinary screenshots, timings, device logs and `replay.json`.
The comparison checks that the inputs and drivers stay unchanged. It matches
the device, sample count, saved RGB checkpoints and all 640 RGBA digests.
Exit code 1 means a visual mismatch.
Invalid evidence, incomplete streams and runs over two minutes per executable
produce exit code 2. The driver's `--stream-rgba` option writes binary output
and is intended for this wrapper. Keep the resulting captures local.

### Full WebGL image and GPU comparison

This separate two-build test runs the same C drive and full renderer in the browser.
It compares 2NN3D revisions. The three-engine comparison above measures a single
opaque pass and has a different workload.

With Emscripten active, use the same source roots and drive pack as above.
Point both builds at this checkout's `drive.cmake`. Supply only trusted builds.
Run from `tests/benchmark` with Python, Playwright and Pillow installed.

```sh
for label in base change; do
  src="$BASE"
  if [ "$label" = change ]; then src="$CHANGE"; fi
  emcmake cmake -S "$src" -B "build/web-$label" -DCMAKE_BUILD_TYPE=Release \
    -DNN3D_BUILD_EXAMPLES=OFF -DNN3D_BUILD_TESTS=OFF \
    -DCMAKE_PROJECT_INCLUDE="$PWD/drive.cmake"
  cmake --build "build/web-$label" --target orbit_drive --parallel
done
python3 -B drive_web.py build/orbit.bin build/web-base build/web-change \
  --channel chrome --angle metal --out results/full-web
```

Omit `--angle metal` off macOS. Omit `--channel chrome` for Playwright Chromium.
The runner serves a private temporary copy of the fixtures and drivers on loopback.
It alternates the order across eight pairs of fresh contexts. Each run warms up
for 48 frames and times 640 frames at browser cadence without a readback per frame.
The CPU interval covers the C update and draw. An asynchronous GPU query covers
the same work on the device. Both can include scheduling delays.

After timing, each build repeats all 640 positions for exact RGBA comparison.
Keep `web.json` and the ten screenshots local. The report includes raw samples,
build hashes, per-frame work counts, GPU timer coverage and late callbacks.
A successful exit means visual parity and complete evidence. It does not imply a
speedup. Exit code 1 reports a changed image. Invalid evidence, a device change,
missing 4× MSAA, inconsistent cadence, or less than 90% timer coverage in any
run produces exit code 2.
