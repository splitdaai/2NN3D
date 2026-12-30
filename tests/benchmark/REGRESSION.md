# Check a renderer change against a committed control

Use this check to catch regressions in the resident WebGL adapter. The
[competitor check](README.md#repeated-gpu-lead) separately measures whether
2NN3D leads Three.js and Babylon.js. A change can pass one and miss the other.

From this directory, install the [benchmark dependencies](README.md) and prepare
the [private Cybertruck pack](ORBIT.md). Use two trusted, locally available
commits that support the resident benchmark API. The build runs code from
both. On an idle machine with hardware WebGL timers, run

```sh
python3 -B regression_run.py HEAD^1 --candidate HEAD --orbit build/orbit.bin \
  --channel chrome --angle metal --out results/pair
python3 -B regression.py results/pair
```

Omit `--angle metal` on other platforms. If this checkout includes the
full-scene adapters, pass `--full-scene` to compare that pipeline in its own
results directory. The first command collects and
scores the suite. The second repeats only the scoring. Use a fresh private
directory for every suite. Retain the raw JSON, replay receipts and images
locally. Never publish drive captures, source assets or the pack.

The collector compiles the committed C trees in temporary directories with
the current checkout's adapters and one set of dependencies. Uncommitted
engine edits do not enter the test. In these results the `stream` slot holds
the **resident control**, marked by `reference: resident-v1` in the manifest.
The other slots hold the resident candidate, Three.js and Babylon.js. Keep
these captures separate from ordinary streaming comparisons.

Each of two independent browser campaigns per profile balances all four
adapters over eight rounds. The white Cybertruck drive and the five controls
share a build. The textured drive uses the same pack with the grit shader.
Each trial includes 640 throughput frames and 640 separately paced frames.
Every campaign needs a matching build and timing receipt from a separate
exact RGBA replay. Missing GPU data beyond 10% of any paired trial, a device
or cadence change, reused traces or incomplete workloads invalidate the run.

For each workload independently, the candidate must satisfy all of these checks.

- Median batch time, batch p95 and paced GPU p95 each cost at most 5% more
  than the control in **each** campaign.
- For each metric, a one-sided exact sign test on paired rounds must reject
  a probability of at most one half of staying strictly below that margin
  at the 5% level. With 16 rounds this takes at least 12 successes. Frames
  within a trial are correlated and do not count as independent trials.
  Thermal drift and background activity can still correlate rounds.
- Callback gaps over 1.5 times the observed interval increase by at most
  one percentage point in each campaign.

Exit 0 indicates a pass. Exit 1 includes both a missed budget and insufficient
evidence of stability. Inspect the per-scene ratios and paired counts before
attributing a slowdown. Exit 2 from the scorer indicates invalid evidence.
Collection errors stop the run before scoring.

## Dedicated GPU workflow

The regular hosted tests check the decision logic with no private data.
The separate Renderer regression lab workflow accepts a manual dispatch on
the default branch and a trusted ancestor's full commit ID. It never uploads
the pack or captures. Keep the workflow disabled on shared runners.

To use it, provide a dedicated, isolated runner labelled `nn3d-renderer-lab`
with Chrome, the documented SDK and Python dependencies on PATH and
`NN3D_ORBIT_PACK` pointing at a read-only local pack. Restrict runner access
to this trusted workflow on the default branch, protect the `renderer-lab`
environment, then set the repository variable `NN3D_RENDERER_LAB` to
`enabled`. A job uses a fresh runner temp directory. Only the decision and
timings appear in the logs.
