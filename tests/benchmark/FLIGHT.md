# Real browser flight comparison

Use two **Release Spaceship** web packages from the same toolchain, built with matching
settings. Each directory must contain `spaceship.html`, `spaceship.js`, `spaceship.wasm`
and `spaceship.data`. The harness reads each package once and serves those exact bytes
inside Playwright. It records file sizes and SHA-256 hashes. Save the source revisions
and build flags with your results.

Run from `tests/benchmark` with Python, Pillow, Playwright and Chrome installed.

```sh
python3 -B -m unittest test_flight
python3 -B flight.py /path/to/baseline /path/to/change \
    --out results/flight-60 --channel chrome --repeats 4 --hz 60
```

Choose a new output directory for each run. Use `--repeats 1` for a smoke test and
an even count of at least four for comparisons. Keep other GPU work idle. Repeat
the experiment at the same settings before drawing conclusions. Simulated input rates
of 60, 75, 90, 120 and 144 Hz are supported. The browser still schedules callbacks
at its own rate, so a 144 Hz simulation on a 60 Hz display cannot verify 144 FPS.

## What runs

1. Measure 30 animation intervals on a blank page. Their median sets the hitch
   threshold. Record the browser version and require one WebGL renderer throughout.
2. Run the playable game in a fresh browser context for each package. After at
   least 30 warmup frames at rest, click the canvas and hold W. Capture exact
   960 × 540 RGB images at launch, during approach (about 1.2 simulated seconds),
   after crossing the first gate (about 2.7 seconds) and after an R reset. Reject
   missing assets, failed progression, blank or frozen scenes and any differing
   pixel. Look in `reference/` and `candidate/` for the PNGs.
3. Use fresh contexts and alternate package order by round, AB then BA. Time a
   continuous flight from takeoff through the first gate. No screenshots, pixel
   reads or browser automation commands occur inside this segment. Require the
   same speed and gate title on every timed frame of every run. Check reset again.
   The title tracks coarse progress. It cannot certify identical hidden state.

## Reading results.json

The game reads a virtual clock advancing by one chosen interval per rendered frame.
The harness detects the current Spaceship HUD's triangle draw to exclude idle
callbacks. It times the browser callback with the **original** high-resolution
clock. Changing the HUD rendering path may require updating that marker.

- `callback_ms` measures elapsed time inside a game animation callback, including
  simulation and graphics submission. GPU work can finish later.
- `gap_ms` measures real time between successive callback starts in each flight.
  Browser and OS scheduling contribute. It omits boundaries between runs.
- `hitches` counts gaps over 1.5 times the calibrated interval. `long_hitches`
  counts the subset over 2.5 times that interval. These estimate scheduling
  stalls. They cannot tell how many frames reached the physical display.
- `summary` pools raw measurements per package and reports the median, nearest-rank
  p95, p99 and maximum. `paired.callback_ratios` divides the candidate median by
  the reference median in each round. Values below one favour the candidate.
  Inspect the slow tail and gap counts even when callback medians improve.

This test compares two builds of the same game. Use the [renderer comparison](README.md)
for Three.js and Babylon.js. The flight data alone cannot establish a cross-engine lead.
