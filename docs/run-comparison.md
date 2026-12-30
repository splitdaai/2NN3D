# Compare native replay runs

Use the repository-level comparison tool to replay one fixture twice and measure
the effect of a single setting or [check repeatability](#inspect-a-replay). From the repository root, using a native build
of the example:

```sh
python3 tools/compare_runs.py run --spec examples/rover/compare.json \
  --binary build/examples/rover/rover --output-dir /tmp/nn3d-rover-pair
```

Capture requires the graphics context used by the game. The command plays the
fixture automatically without interactive input. Choose a new output directory
to keep the evidence, or omit it to use a temporary directory. Use `compare` to
recheck saved evidence without opening a window:

```sh
python3 tools/compare_runs.py compare --spec examples/rover/compare.json \
  --baseline /tmp/nn3d-rover-pair/baseline.json \
  --candidate /tmp/nn3d-rover-pair/candidate.json
```

Each JSON record needs its matching `.ppm` capture beside it. The tool also
checks the recorded replay digest against the spec's fixture at comparison time.

Rover runs the solo game with a fixed camera and the default graphics quality.
Its replay options are `--meshlets`, `--grayscale`, `--lod=lean` and `--lod=full`.
The build lists the course, models, sounds, textures, JSON data and packs for
the runner so a change to a packaged input invalidates a comparison.
The build records the application commit when Git can resolve it, or
`unknown` otherwise. Separate digests identify the executable and staged
assets, so editing an asset does not require relinking the executable.

## Connect a game

The tool invokes the native executable with
`--nn3d-replay FILE CAPTURE.ppm ACTION_IDS` followed by game arguments.
`ACTION_IDS` is a comma-separated list of distinct IDs in fixture slot order.
Invalid IDs are rejected before game creation. The engine removes
those four arguments before calling `game_create`. When `runner_requested()`
is true, call [runner_configure](../include/nn3d/runner.h) there with the
window, render counters, settings, simulation rate, packaged asset paths and
step, draw and gameplay hash callbacks. Check for `RUNNER_OK` before returning
success from `game_create`. Include the scene path exactly once in the asset list.
The runner hashes each file beside the executable using FNV-1a 64. Reserve
standard output for the JSON record and send game diagnostics to standard error.
Playback failures report a named runner status on standard error, including
the affected path for an asset, recording or capture failure.

Games using `nn3d_stage_assets` can set the target's `NN3D_REPLAY_INVENTORY`
property to a filename before staging, as in [Rover](../examples/rover/CMakeLists.txt).
Ship that file beside the executable. Set `runner_config_t.inventory` to its name
and leave `assets` and `asset_count` empty. The runner reads up to 1,024 staged paths
in a 64 KiB list. Adding or removing files updates the list without relinking.
Games with a fixed list can instead pass `assets` and `asset_count` directly.

The fixture must match the configured step rate and action count. The native
runner accepts up to 1,048,576 ticks. Each frame duration runs from input
application through the return from swap. A run of N ticks produces N frame
durations and N − 1 intervals between completed swaps. The engine draws the
last pose again without stepping or swapping for the PPM capture, keeping
readback outside the timed frames. The draw callback must leave gameplay
state unchanged.

## Write a spec

Start with the [Rover spec](../examples/rover/compare.json). Its fields
apply to any native game that configures the nn3d replay runner.
Choose exactly one of `variable` and `repeat`.

| Field | Value |
| --- | --- |
| `version` | Schema version `1`. |
| `fixture` | Replay path relative to the spec file, or an absolute path. |
| `ticks` | Expected number of playback ticks. |
| `action_ids` | Explicit list of game action IDs in recorded slot order. |
| `settings` | All declared settings that must have the specified values in both records. |
| `variable` | Setting `name`, distinct `baseline` and `candidate` values, and a `visual` boolean. When `visual` is true, at least one captured pixel must change. |
| `repeat` | Per-tick work limits as inclusive `[minimum, maximum]` pairs. The game must enable inspection. |
| `baseline_args`, `candidate_args` | Additional command-line arguments passed to the game as separate strings for each run. |
| `match_fields` | Additional run record fields to match, with dot notation for nested fields. |
| `budget_fps` | Optional integer frame rates used to count swap intervals strictly over each frame period. |

The runner emits the build identity, starting scene, asset identity, settings,
action order, per-tick gameplay hashes and render measurements. The tool checks
the fixture, build, scene, assets, initial scene hash, resolution and gameplay
hashes for consistency. It checks both recorded action maps and both sets of
declared settings directly against the spec.

The tool prints a JSON verdict on standard output. On success, `status` is
`matched` and the report includes the spec, matched ticks, changed pixel count,
and each run's frame duration and swap interval distributions. The median uses
the middle sample or the mean of the middle two samples. P95 and p99 use
nearest rank. Per-tick draw and triangle counts appear in replay order.
Budgets come from the spec and report counts without rejecting a run for its
timing. A rejection exits with status 1 and identifies the differing field,
such as `action_ids[0]` or `settings.grayscale`.

The synthetic tests run without a graphics context:

```sh
python3 -B tools/test_compare_runs.py
```

## Inspect a replay

Set `runner_config_t.inspect` and use the same arguments and settings in both runs,
as in the [Spaceship example](../examples/spaceship/README.md#inspect-a-flight).
The native runner reserves inspection rows before playback and writes them after
capture. `replay_buffer_bytes` counts allocated step, sample and inspection arrays.
It excludes other CPU allocations, driver overhead and GPU memory.

Each report's `inspector` includes stage distributions, peak work per tick and
the first slowest frame with its zero-based tick, CPU costs and work counters.
`step_ns` includes applying input and advancing the game. `draw_ns` covers the
draw callback, including the HUD. `swap_ns` covers submission and waiting in
the window swap. These three intervals sum to the measured frame time.
If the renderer requests GPU timing, `gpu_ns` records only fresh asynchronous
results. A sample describes an earlier draw and can be absent. Distributions
skip nulls and `fresh_gpu_samples` counts valid results, including zero.

Repeat checks compare device, vsync, replay buffer sizes and every work counter
at every tick. `draw_calls`, `triangles`, `program_binds` and `texture_binds` cover
the renderer pass. `stream_bytes` counts streamed vertex and instance buffers,
excluding texture uploads, static meshes and uniforms. `hud_draws` and
`hud_bytes` count subsequent HUD draws and vertex uploads separately.
The spec can constrain any of these counters. Timing is informational.

The two final RGB captures must be nonuniform and pixel-identical. This checks
the same binary on one device. It cannot detect a visual change shared by
both runs or a mismatch confined to an earlier frame. Retain reference-image
and gameplay tests when reviewing changes across revisions.
