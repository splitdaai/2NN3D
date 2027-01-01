# Measuring frame time

A game can keep a caller-owned `perf_t` from [perf.h](../include/nn3d/perf.h). Pick the history length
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
The [GPU harness](../tests/gpu/profile.c) shows a working client. Measurements never feed back into
the fixed-step simulation.

For a spike, inspect `perf_summary_t.p95_ns` and `worst`. The latter retains all scopes
and counters for the slowest frame. `worst_index` counts from zero at the oldest retained frame.
`renderer.stats.stream_bytes` counts vertex and instance data streamed during `render_draw`.
Read `hud_draws` and `hud_bytes` after drawing the HUD and before the next `render_draw`.
The [Spaceship replay](../examples/spaceship/README.md#inspect-a-flight) reports the slowest tick
and checks work limits without making test success depend on host speed.
