# Rover render queue and level of detail

[Source tested at `63eed06`](https://github.com/splitdaai/2NN3D/tree/63eed0681f1a97cfccf951b1ed9068712adadfe0)

The same fixed crate changed mesh on the same frames on macOS and WebGL 2.
Lean submitted **58,656 fewer triangles per tour (2.50%)**. Median frame intervals
were nearly unchanged. Full keeps the detailed mesh close up in the standard
package. The smaller web package defaults to lean and omits the fine mesh.

## Transitions

The camera retraced the tour through each numbered pose. These 1280 × 720 JPEG
previews come from 2560 × 1440 renders. The HUD counts all visible props in
fine / trim / box order. The middle crate is the tracked prop.

| Pose | macOS OpenGL | Chrome WebGL 2 |
| --- | --- | --- |
| Full 1, cutout slats | ![Native close-up](native-full-1.jpg) | ![Web close-up](web-full-1.jpg) |
| Full 46, last fine | ![Native fine](native-full-46.jpg) | ![Web fine](web-full-46.jpg) |
| Full 47, first trim | ![Native trim](native-full-47.jpg) | ![Web trim](web-full-47.jpg) |
| Lean 84, last trim | ![Native lean trim](native-lean-84.jpg) | ![Web lean trim](web-lean-84.jpg) |
| Lean 85, first box | ![Native box](native-lean-85.jpg) | ![Web box](web-lean-85.jpg) |

## Frame intervals

Release builds ran on Apple M4 Pro with native OpenGL and headless Chrome
158.0.8127.108 using ANGLE Metal, WebGL 2 and Emscripten 7.0.5. Each run
warmed up for 12 callbacks and measured 120 fixed poses at 2560 × 1440.
The table shows the median of three runs for each timing statistic. Intervals
include display scheduling. They cannot establish a GPU speedup.

| Target | Preset | Triangles including shadows | Fine / trim / box frames | Median (ms) | p95 (ms) |
| --- | --- | ---: | --- | ---: | ---: |
| Native | Full | 2,341,908 | 47 / 73 / 0 | 8.331 | 10.178 |
| Native | Lean | 2,283,252 | 0 / 85 / 35 | 8.330 | 9.220 |
| WebGL 2 | Full | 2,341,908 | 47 / 73 / 0 | 17 | 18 |
| WebGL 2 | Lean | 2,283,252 | 0 / 85 / 35 | 17 | 17 |

Run `rover --lod=full --lod-run` or open `rover.html?lod=full&lod-run=1`.
Repeat with `lean`. To hold a pose, replace the run option with
`--lod-frame=47` or `lod-frame=47`. Native captures used a temporary
pre-swap framebuffer readback. Browser captures used the held canvas.
Timing runs used the unmodified executables.

## Browser downloads

Fresh Chrome contexts loaded all four Rover files over local HTTP with caching
and compression disabled. Chrome Resource Timing reports each response body
and estimates an extra 300 bytes per response in `transferSize`.

| Build | HTML | JS | WASM | Data | Body bytes | Transfer bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Complete | 19,598 | 192,172 | 1,103,447 | 559,382 | 1,874,599 | 1,875,799 |
| Thin | 19,598 | 192,106 | 1,103,274 | 521,693 | 1,836,671 | 1,837,871 |

The compile-time option `-DNN3D_ROVER_THIN=ON` saved **37,928 bytes (2.02%)**.
Choosing lean at runtime alone leaves the preload unchanged. The thin build
kept the crate visible for all 120 frames on its default lean preset (85 trim,
35 box) and on full with the finest level capped at trim (120 trim).

## Engine checks

All 34 native and 20 WebAssembly CTests passed with warnings as errors.
Both GPU harnesses reported 20 draws with 2 texture binds, a blended centre
of (128, 0, 64), and cutout samples of 0 and 255. Swapping blended insertion
order and hiding the rear blend behind an opaque quad preserved the expected
pixels. The selected triangle was submitted in both passes.

The strict opaque golden check passed on both targets. Native matched the
reference exactly. WebGL differed from the reference by at most one channel
value. The 320 × 180 WebGL RGBA readback matched the same scene from
`9d3b198` byte for byte. Both SHA-256 digests were
`5bf7ff0cdaf5a2cecc8fc39d9686679e9b6981f11d3cbb39652e739893473018`.
