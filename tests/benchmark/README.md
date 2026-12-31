# Cybertruck and WebGL 2 renderer comparison

The default benchmark drives the Steel Cybertruck for 640 frames through Copper
Wash. Prepare the [local drive](ORBIT.md) from a trusted Orbit Rush checkout
at `ORBIT_DIR`. The extractor executes the game scripts. Keep the game,
pack and images local. The five synthetic controls can run without game code.
To compare two committed 2NN3D builds, use the [resident regression check](REGRESSION.md).

Run from this directory. Use an active Emscripten SDK, a host C compiler, Git, tar, Node
and Python with Playwright and Pillow. The reference run used Emscripten 7.0.5, Node 24,
Playwright 1.62.0 and Pillow 12.2.0. The regular engine build has no new dependencies.
For game tests, see [Copper Wash](ORBIT.md) and [Spaceship](FLIGHT.md).

```sh
npm ci --ignore-scripts --no-audit --no-fund
npm test
mkdir -p build
node orbit.mjs "$ORBIT_DIR" build/orbit.bin
npm run build -- 12459fdab2e93e73c3634f4d8b8dc4887d4b7b54 --orbit
python3 -B run.py --channel chrome --angle metal --out results/copper
python3 -B replay.py results/copper/results.json
python3 -B report.py results/copper
python3 -B strict.py results/copper/results.json
```

Use `--split-tints` on a second build of the city test to update the 8,192 window
colors independently of their fixed poses. The engine still receives the same
interleaved input. Timings include gathering the RGB data, and the manifest records
the option. Compare `uploads` in the city audits with the default build and replay
each result before rebuilding. This measures transfers separately from GPU time.

The build includes `build/orbit.bin` when present. Use `--orbit` to require it
before compiling. Once generated, reuse that file until changing the input.
A missing pack never silently substitutes a different scene.

The optional build argument is a trusted, locally available Git revision with the
compatible instance pass. It builds that revision's streaming control from an archive
of the required sources. Without the argument, the control uses the current streaming
code, including any improvements shared with resident rendering. Check the baseline SHA
and bundle hashes in `build/manifest.json`. The runner verifies these hashes before use.

Omit `--angle metal` on other platforms. Omit `--channel chrome` to use Playwright's Chromium
after `python3 -m playwright install chromium`. Check the reported GPU before comparing
machines. The runner serves only `build/` on an ephemeral loopback port. Use a new
`--out` directory per experiment. The interactive `report.html` is standalone. Keep the
`results.json` and PNGs to audit the run. An example quick check follows.

```sh
python3 -B run.py --scenes forest flight --repeats 1 --groups 6 --pacing 0 --out results/smoke
```

### Matched full scene

Add `--full-scene` at build time for a matched multi-pass benchmark. It works with
the Cybertruck, textured Cybertruck and all five controls. The default build still
measures one opaque pass. Use fresh output paths and replay each build before
replacing it. The commands below assume the local drive is ready.

```sh
npm run build -- --full-scene --orbit
python3 -B run.py --channel chrome --out results/drive-full
python3 -B replay.py results/drive-full/results.json
python3 -B report.py results/drive-full
python3 -B run.py --channel chrome --controls --out results/controls-full
python3 -B replay.py results/controls-full/results.json
python3 -B report.py results/controls-full
npm run build -- --full-scene --orbit --textured
python3 -B run.py --channel chrome --out results/grit-full
python3 -B replay.py results/grit-full/results.json
python3 -B report.py results/grit-full
```

Each frame updates the same poses once. Each adapter submits all geometry twice,
first to a 2048 × 2048 directional depth map and then to a full-resolution
RGBA16F colour target with 24-bit depth. The contenders reuse dynamic buffer
updates across views. The streaming control still streams every draw.
The shared WebGL 2 display pass reconstructs world positions from camera depth,
uses the production 2NN3D receiver-plane shadow filter, attenuates its
contribution in fog, tone maps and applies a display gamma. The shadow map follows the camera at a fixed scale and
fades at its edges. The build requires `EXT_color_buffer_float` on every adapter.

The runner checks viewport and geometry totals by framebuffer after timing. It
also disables shadow attenuation for an extra resolve at frame zero to verify a
visible contribution. All four adapters must agree on the affected pixel count,
checkpoints and full RGBA replay. The report includes both geometry views and
one fullscreen triangle. The manifest labels this workload `full-scene-v1`.
Compare campaigns with identical manifests.

The measured frame includes both submissions, framebuffer changes, the common
post-processing work and graphics state restoration. Material input remains the
same vertex tints, sun, ambient light, fog and optional sRGB terrain across engines.
This compares a controlled full scene. It does not rank each engine’s own shadow
implementation, production post stack, game loop or simulation. For the complete
2NN3D `render_draw` path across revisions, use the separate [drive test](ORBIT.md).

### Shader control

By default all three contenders use the matched opaque white shader. The C
renderer checks the uploaded texture before skipping the 1×1 white lookup.
The original adapter comparison remains available with `--original` at build
time. It includes the texture lookup in Three.js and Babylon.js and is
ineligible for strict scoring. The older `--shared-white` flag still works.

For the Cybertruck route, [`--orbit --textured`](ORBIT.md#compare-textured-terrain)
enables a matched sRGB terrain texture and trilinear sampling in all four
adapters. Run the same strict checks in a separate campaign. This mode requires
the drive pack and a host C compiler.

### Index sharing

The opaque WebGL path can reuse vertex transforms across faces on small repeated
meshes. Both JS adapters test the same normal and position conditions and use
the same shader as the C renderer. The default JS draws use the source indices,
while the C resident may reuse identical positions for the first two corners
of each triangle. Its final corner supplies the original face normal. The
triangle order and quantity stay the same. Smooth meshes retain their indices.

Build with `--shared-indices` to apply the same index optimization to both JS
adapters. Run the five controls again in a fresh directory. Compare that run
separately to distinguish mesh preparation from submission overhead. Check
`faceIndices` in the manifest. Neither mode changes the Copper Wash poses.

### Synthetic controls

For controls alone, install dependencies and run the build above without
`--orbit` or the extraction step. Keep the results separate from Copper Wash.

```sh
python3 -B run.py --channel chrome --angle metal --controls --out results/controls
python3 -B replay.py results/controls/results.json
python3 -B report.py results/controls
python3 -B strict.py results/controls/results.json
```

## What runs

- Forest renders 100,000 pines plus the river and banks.
- City moves 256 light sources. Each shades its own tower's window strips on the CPU.
- Physics samples 1,000 independent ballistic trajectories with elastic ground bounces.
- Flight advances at 120 m/s and refills a ring of terrain rows. Updated spans are
  available to all three adapters.
- Arena animates 64 articulated figures using synthetic 10 Hz movement updates.

All adapters receive the same geometry, per-frame updates, camera, 32-byte instance
layout and triangle order. On the drive the three contenders group adjacent meshes
by pose and rebase the original indices on upload. The streaming reference keeps
all the original batches. Build with `--separate` to disable grouping across all
adapters. The manifest records the selected layout. The browser uses a single-sample RGBA canvas with depth,
an opaque albedo (white by default) and no display transform. All geometry is submitted. Each
2NN3D batch has one enclosing cell. The optimized JS adapters use explicit instance
counts and fixed batch membership. Three.js uses InstancedBufferGeometry with
RawShaderMaterial. Babylon.js uses interleaved instance buffers with ShaderMaterial.
Both call their scene renderer and receive the selected production opaque shader from
`src/gfx/glsl_instances.c`. The C adapter invokes mesh and texture upload, validation and
the production `render_instances_draw` pass in WebAssembly. This deliberately bypasses
the rest of `render_draw`, including its scene queue and display passes. The control
retains the shader of the selected engine revision. The C renderer may issue an
array draw for an identity index stream. This submits the same vertices in the same order.

The default benchmark isolates instance rendering. It cannot rank complete games, the engines'
physics solvers, live network latency, per-pixel light selection, post-processing, or
mobile performance. JavaScript and WebAssembly code sizes cover only what these adapters
link. Results include local startup, JS heap and backing storage after collection, and
Wasm linear-memory capacity separately. No counter measures total process or GPU memory.

## Reading the numbers

Runs balance the order of four fresh contexts in one browser. Use multiples of four
repeats and keep the machine otherwise idle. The default target is 1280 × 720.
Each timed group starts after draining the previous group. CPU submission samples
the first draw after its scene update. Wall time includes the full group and a blocking
one-pixel read, divided by frames per group. Disjoint GPU timer queries span the group,
so they may include idle time. Invalid or unavailable queries are omitted. Timing
components overlap. Browser animation intervals and synthetic key-to-readback samples
are measured separately. Neither a drained group nor a callback measures scanout.

After timing, the runner instruments array and indexed draw and buffer upload calls. It rejects
incorrect triangle totals, GL errors, blank or frozen frames, changed replay images and
any RGB mismatch against the control at frames 0, 1, 61, 137 and 240. Frame 1 exercises
a partial terrain update. The report pools the samples per scene, shows medians and
p95s, and uses a 5% tie band for comparisons with the fastest rival in each scene.
The band is a practical cutoff. Repeat runs are necessary for small differences.

`consistency.py` checks the five synthetic scenes or the standalone drive, at least four rounds, matching frame
hashes, equal triangle counts, and a complete set of positive wall samples. Each
scene and the equally weighted geometric mean must beat each rival by at least
5% on pooled median wall time and win at least 75% of paired round medians.
A difference under one nanosecond between round medians counts as a tie
to ignore floating point noise. The p95 column reports tail cost separately. Pass files from
identical builds, devices and configurations to check each run as well as the
pool. Exit codes 0, 1 and 2 indicate a consistent win, an unmet target and
invalid evidence respectively.

Run `replay.py` before rebuilding. It uses four independent WebGL contexts and
checks every RGBA pixel against the streaming reference at every frame index from
the timed sequence. It stops on the first difference. This additional readback
happens in a separate browser session and does not contribute to timings.

## Individual frames and stronger acceptance checks

The batch measurement estimates throughput. It can hide a stall inside eight
frames. A second pass draws once per animation callback and saves individual CPU
durations, asynchronous GPU timings, animation timestamps and actual callback
gaps. The loop has no blocking pixel reads. To cover the full drive at display
cadence, repeat with `--pacing 640`. For a separate one-draw GPU timer
diagnostic, use `--groups 640 --batch 1`. The latter drains after every
frame and changes the workload. Keep those timings separate. Compare the
paced GPU p95 with callback gaps and the batched GPU timer to spot scheduling
noise. Never subtract time measured with a blank canvas. Unavailable GPU samples remain
missing. A hidden tab invalidates the trace.

The default run uses the strict settings. Run the following to repeat it in a fresh directory.

```sh
node build.mjs 12459fdab2e93e73c3634f4d8b8dc4887d4b7b54 --orbit
python3 -B run.py --channel chrome --angle metal --groups 80 --warmup 144 \
  --repeats 8 --pacing 64 --inputs 3 --out results/strict
python3 -B replay.py results/strict/results.json
python3 -B report.py results/strict
python3 -B strict.py results/strict/results.json
python3 -B -m unittest discover
```

Every four rounds, each renderer appears in each position once and follows
each other renderer once. Use at least eight rounds in multiples of four,
at least 40 batches covering frame 240, and 60 or more individually paced
frames per trial. The scorer checks the observed order. Replaying the full
throughput sequence followed by the paced sequence writes
`results.replay.json`. Its digest binds the receipt to the complete timing
file, including bundle identities. A modified timing file needs a new replay.

A strict pass requires every scene to satisfy all of the following against
each rival on the same browser, GPU and workload.

- At least 5% lower median batch time per frame, both pooled and in at
  least seven eighths of paired round medians.
- No more than 5% higher p95 on either amortized batches or individual GPU
  samples, with at least 90% GPU sample coverage per trial for both renderers.
- At most one extra percentage point of callback gaps longer than 1.5 times
  the observed median animation interval. The report includes the worst gap,
  p99, and longest consecutive hitch streak within a trial.
- Exact RGBA agreement during replay. A missing receipt, changed cadence or
  malformed input prevents a verdict. Exit codes are 0 for a pass, 1 for a
  missed target and 2 for invalid evidence.

### Repeated GPU lead

A strict pass alone allows a small GPU regression. For a repeatable lead, run
and replay at least two fresh campaigns, keeping the build and settings fixed.
Check the drive and the five controls separately.

```sh
python3 -B strict.py --lead results/copper-1/results.json results/copper-2/results.json
```

Every campaign must pass the strict checks **and** record a lower paced GPU
p95 against each rival in each scene. A tie misses the target. No pooling
can hide a failed run. The command rejects reused wall or GPU traces, missing
replays, mismatched inputs and median callback intervals differing by over 10%.

These are engineering cutoffs. They do not establish statistical significance
or physical display FPS. Browser scheduling, GPU disjoint events and thermal
state matter. Repeat under comparable conditions and retain failures.

### Sensitivity to run order

After `strict.py --lead`, use those same result files to see how much the GPU
p95 ratio depends on particular campaigns and four-round rotations.

```sh
python3 -B uncertainty.py results/copper-1/results.json results/copper-2/results.json
```

Each rotation balances all four renderer positions and all ordered neighbours.
The diagnostic draws campaigns with replacement, then draws whole rotations
with replacement within each selected campaign. Each of 2,000 draws (seed 0)
uses identical selections for all engines. The ratio divides the pooled 2NN3D
GPU p95 by the rival's pooled GPU p95. Below 1 favours 2NN3D.

The output shows the middle 95% of resampled ratios, the number of rotations
with a lower p95 and the pooled ratio after dropping each campaign in input
order. Add `--json` for raw values. Every rotation needs 90% GPU coverage per
contender for this diagnostic. Few independent campaigns limit inference.
These ranges describe sensitivity to the recorded timings. They do not
establish significance or change the strict decision.

## Game workloads

- [Orbit Rush](ORBIT.md) compares a locally extracted Cybertruck and Copper
  Wash route with the same 640 camera samples on each renderer. A separate
  native driver checks the complete C renderer across revisions.
- [Spaceship](FLIGHT.md) compares complete browser game packages with real
  callback timings and a separate exact screenshot pass.
